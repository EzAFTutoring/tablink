#include "server.h"
#include <algorithm>
#include <cstring>

std::shared_ptr<const std::vector<uint8_t>> make_payload(const void* p, size_t n) {
    auto v = std::make_shared<std::vector<uint8_t>>((const uint8_t*)p, (const uint8_t*)p + n);
    return v;
}

static bool send_all(SOCKET s, const uint8_t* p, size_t n) {
    while (n > 0) {
        int r = send(s, (const char*)p, (int)std::min<size_t>(n, 1 << 20), 0);
        if (r <= 0) return false;
        p += r; n -= (size_t)r;
    }
    return true;
}

static bool recv_all(SOCKET s, uint8_t* p, size_t n) {
    while (n > 0) {
        int r = recv(s, (char*)p, (int)n, 0);
        if (r <= 0) return false;
        p += r; n -= (size_t)r;
    }
    return true;
}

// ---------------------------------------------------------------- Client

Client::~Client() { stop(); }

void Client::start_sender() {
    sender_ = std::thread([this] {
        while (alive) {
            WsMessage m;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [&] { return !queue_.empty() || !alive; });
                if (!alive) break;
                m = std::move(queue_.front());
                queue_.pop_front();
            }
            if (!send_frame_now(m.binary ? 0x2 : 0x1, m.data->data(), m.data->size())) {
                alive = false;
                break;
            }
        }
    });
}

void Client::stop() {
    alive = false;
    cv_.notify_all();
    if (sock != INVALID_SOCKET) { shutdown(sock, SD_BOTH); }
    if (sender_.joinable() && sender_.get_id() != std::this_thread::get_id()) sender_.join();
    if (sock != INVALID_SOCKET) { closesocket(sock); sock = INVALID_SOCKET; }
}

void Client::enqueue(const WsMessage& m) {
    if (!alive) return;
    std::lock_guard<std::mutex> lk(mu_);
    if (m.is_video) {
        // Wait for a keyframe after a drop, so the tablet never decodes a broken picture.
        if (needs_key && !m.is_key) return;
        size_t pending = 0;
        for (auto& q : queue_) pending += q.is_video ? 1 : 0;
        if (pending >= 3) {
            // The tablet is falling behind: throw away queued video and resync on a keyframe.
            queue_.erase(std::remove_if(queue_.begin(), queue_.end(), [](const WsMessage& q) { return q.is_video; }),
                         queue_.end());
            if (!m.is_key) { needs_key = true; return; }
        }
        if (m.is_key) needs_key = false;
    }
    queue_.push_back(m);
    cv_.notify_one();
}

bool Client::send_frame_now(uint8_t opcode, const uint8_t* data, size_t len) {
    std::lock_guard<std::mutex> lk(send_mu_);
    uint8_t hdr[10];
    size_t hl = 0;
    hdr[hl++] = 0x80 | opcode;
    if (len < 126) {
        hdr[hl++] = (uint8_t)len;
    } else if (len < 65536) {
        hdr[hl++] = 126;
        hdr[hl++] = (uint8_t)(len >> 8);
        hdr[hl++] = (uint8_t)len;
    } else {
        hdr[hl++] = 127;
        for (int i = 7; i >= 0; --i) hdr[hl++] = (uint8_t)((uint64_t)len >> (i * 8));
    }
    return send_all(sock, hdr, hl) && (len == 0 || send_all(sock, data, len));
}

// ---------------------------------------------------------------- Server

bool Server::start(int port, const std::string& page_html) {
    page_ = page_html;
    listen_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_ == INVALID_SOCKET) return false;
    BOOL yes = TRUE;
    setsockopt(listen_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&yes, sizeof(yes));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(listen_, (sockaddr*)&a, sizeof(a)) != 0) {
        logf("Could not use port %d (is TabLink already running?)", port);
        return false;
    }
    if (listen(listen_, 8) != 0) return false;
    std::thread([this] { accept_loop(); }).detach();
    return true;
}

void Server::accept_loop() {
    for (;;) {
        SOCKET s = accept(listen_, nullptr, nullptr);
        if (s == INVALID_SOCKET) { Sleep(50); continue; }
        BOOL nd = TRUE;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&nd, sizeof(nd));
        std::thread([this, s] { handle_connection(s); }).detach();
    }
}

static std::string header_value(const std::string& req, const char* name) {
    std::string lower = req;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    std::string key = std::string("\r\n") + name + ":";
    std::transform(key.begin(), key.end(), key.begin(), ::tolower);
    size_t p = lower.find(key);
    if (p == std::string::npos) return "";
    p += key.size();
    size_t e = req.find("\r\n", p);
    std::string v = req.substr(p, e - p);
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
    return v;
}

void Server::handle_connection(SOCKET s) {
    std::string req;
    char buf[2048];
    while (req.find("\r\n\r\n") == std::string::npos && req.size() < 16384) {
        int r = recv(s, buf, sizeof(buf), 0);
        if (r <= 0) { closesocket(s); return; }
        req.append(buf, r);
    }
    size_t sp1 = req.find(' '), sp2 = req.find(' ', sp1 + 1);
    std::string path = (sp1 != std::string::npos && sp2 != std::string::npos) ? req.substr(sp1 + 1, sp2 - sp1 - 1) : "/";

    std::string ws_key = header_value(req, "Sec-WebSocket-Key");
    if (path.rfind("/ws", 0) == 0 && !ws_key.empty()) {
        std::string accept = base64(sha1(ws_key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
        std::string resp =
            "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
        send_all(s, (const uint8_t*)resp.data(), resp.size());
        auto c = std::make_shared<Client>(s, next_id_++);
        c->start_sender();
        {
            std::lock_guard<std::mutex> lk(clients_mu_);
            clients_.push_back(c);
        }
        logf("Tablet connected (#%d)", c->id);
        if (on_connect) on_connect(*c);
        client_loop(c);
        logf("Tablet disconnected (#%d)", c->id);
        {
            std::lock_guard<std::mutex> lk(clients_mu_);
            clients_.erase(std::remove(clients_.begin(), clients_.end(), c), clients_.end());
        }
        c->stop();
        return;
    }

    std::string body, type = "text/html; charset=utf-8", status = "200 OK";
    if (path == "/" || path.rfind("/?", 0) == 0 || path == "/index.html") {
        body = page_;
    } else if (path == "/manifest.json") {
        type = "application/manifest+json";
        body = R"({"name":"TabLink","short_name":"TabLink","display":"fullscreen","start_url":"/","background_color":"#000000","theme_color":"#000000"})";
    } else {
        status = "404 Not Found";
        body = "Not found";
        type = "text/plain";
    }
    std::string resp = "HTTP/1.1 " + status + "\r\nContent-Type: " + type +
                       "\r\nCache-Control: no-store\r\nContent-Length: " + std::to_string(body.size()) +
                       "\r\nConnection: close\r\n\r\n" + body;
    send_all(s, (const uint8_t*)resp.data(), resp.size());
    shutdown(s, SD_SEND);
    closesocket(s);
}

void Server::client_loop(std::shared_ptr<Client> c) {
    std::vector<uint8_t> msg;
    uint8_t msg_op = 0;
    while (c->alive) {
        uint8_t h[2];
        if (!recv_all(c->sock, h, 2)) break;
        bool fin = h[0] & 0x80;
        uint8_t op = h[0] & 0x0F;
        bool masked = h[1] & 0x80;
        uint64_t len = h[1] & 0x7F;
        if (len == 126) {
            uint8_t e[2];
            if (!recv_all(c->sock, e, 2)) break;
            len = (e[0] << 8) | e[1];
        } else if (len == 127) {
            uint8_t e[8];
            if (!recv_all(c->sock, e, 8)) break;
            len = 0;
            for (int i = 0; i < 8; ++i) len = (len << 8) | e[i];
        }
        if (len > (16u << 20)) break;
        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked && !recv_all(c->sock, mask, 4)) break;
        std::vector<uint8_t> payload((size_t)len);
        if (len && !recv_all(c->sock, payload.data(), (size_t)len)) break;
        if (masked)
            for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= mask[i & 3];

        if (op == 0x8) { c->send_frame_now(0x8, nullptr, 0); break; }      // close
        if (op == 0x9) { c->send_frame_now(0xA, payload.data(), payload.size()); continue; } // ping
        if (op == 0xA) continue;                                               // pong
        if (op != 0) { msg.clear(); msg_op = op; }
        msg.insert(msg.end(), payload.begin(), payload.end());
        if (!fin) continue;
        if (msg_op == 0x1 && on_text) on_text(*c, std::string(msg.begin(), msg.end()));
        else if (msg_op == 0x2 && on_binary) on_binary(*c, msg.data(), msg.size());
        msg.clear();
    }
    c->alive = false;
}

void Server::broadcast(const WsMessage& m) {
    std::lock_guard<std::mutex> lk(clients_mu_);
    for (auto& c : clients_) c->enqueue(m);
}

void Server::send_text(Client& c, const std::string& s) {
    WsMessage m;
    m.binary = false;
    m.data = make_payload(s.data(), s.size());
    c.enqueue(m);
}

int Server::client_count() {
    std::lock_guard<std::mutex> lk(clients_mu_);
    return (int)clients_.size();
}

bool Server::any_client_needs_key() {
    std::lock_guard<std::mutex> lk(clients_mu_);
    for (auto& c : clients_)
        if (c->needs_key) return true;
    return false;
}
