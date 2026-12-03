// TabLink host: HTTP + WebSocket server that serves the tablet page and streams video.
#pragma once
#include "util.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <thread>

struct WsMessage {
    bool binary = true;
    bool is_video = false;
    bool is_key = false;
    std::shared_ptr<const std::vector<uint8_t>> data;
};

class Client {
public:
    explicit Client(SOCKET s, int id) : sock(s), id(id) {}
    ~Client();
    void start_sender();
    void stop();
    // Queue a message. Video frames are dropped when the tablet falls behind.
    void enqueue(const WsMessage& m);
    bool send_frame_now(uint8_t opcode, const uint8_t* data, size_t len);

    SOCKET sock;
    int id;
    std::atomic<bool> alive{true};
    std::atomic<bool> needs_key{true};

private:
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<WsMessage> queue_;
    std::thread sender_;
    std::mutex send_mu_;
};

class Server {
public:
    using TextHandler = std::function<void(Client&, const std::string&)>;
    using BinaryHandler = std::function<void(Client&, const uint8_t*, size_t)>;
    using ConnectHandler = std::function<void(Client&)>;

    bool start(int port, const std::string& page_html);
    void broadcast(const WsMessage& m);
    void send_text(Client& c, const std::string& s);
    int client_count();
    bool any_client_needs_key();

    TextHandler on_text;
    BinaryHandler on_binary;
    ConnectHandler on_connect;

private:
    void accept_loop();
    void handle_connection(SOCKET s);
    void client_loop(std::shared_ptr<Client> c);

    SOCKET listen_ = INVALID_SOCKET;
    std::string page_;
    std::mutex clients_mu_;
    std::vector<std::shared_ptr<Client>> clients_;
    std::atomic<int> next_id_{1};
};

std::shared_ptr<const std::vector<uint8_t>> make_payload(const void* p, size_t n);
