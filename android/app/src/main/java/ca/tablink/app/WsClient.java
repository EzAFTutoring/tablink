package ca.tablink.app;

import java.io.BufferedInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.Base64;

/** Minimal WebSocket client for the TabLink host (same protocol as the browser page). */
final class WsClient {
    interface Listener {
        void onText(String text);
        void onBinary(byte[] data, int len);
    }

    private final Socket socket = new Socket();
    private InputStream in;
    private OutputStream out;
    private final Object writeLock = new Object();
    private final SecureRandom random = new SecureRandom();
    private volatile boolean closed;

    void connect(String host, int port, int timeoutMs) throws IOException {
        socket.setTcpNoDelay(true);
        socket.setReceiveBufferSize(4 << 20);
        socket.connect(new InetSocketAddress(host, port), timeoutMs);
        in = new BufferedInputStream(socket.getInputStream(), 1 << 16);
        out = socket.getOutputStream();

        byte[] keyBytes = new byte[16];
        random.nextBytes(keyBytes);
        String key = Base64.getEncoder().encodeToString(keyBytes);
        String req = "GET /ws HTTP/1.1\r\nHost: " + host + ":" + port + "\r\nUpgrade: websocket\r\n"
                + "Connection: Upgrade\r\nSec-WebSocket-Key: " + key + "\r\nSec-WebSocket-Version: 13\r\n\r\n";
        out.write(req.getBytes(StandardCharsets.US_ASCII));
        out.flush();

        // Read the HTTP response headers.
        StringBuilder sb = new StringBuilder();
        while (sb.length() < 4 || !sb.substring(sb.length() - 4).equals("\r\n\r\n")) {
            int c = in.read();
            if (c < 0) throw new IOException("Connection closed during handshake");
            sb.append((char) c);
            if (sb.length() > 8192) throw new IOException("Bad handshake");
        }
        if (!sb.toString().startsWith("HTTP/1.1 101")) throw new IOException("Not a TabLink host");
    }

    /** Blocks, delivering messages until the connection closes. */
    void run(Listener l) throws IOException {
        byte[] buf = new byte[1 << 20];
        byte[] assembled = null;
        int assembledLen = 0, assembledOp = 0;
        while (!closed) {
            int b0 = readByte(), b1 = readByte();
            boolean fin = (b0 & 0x80) != 0;
            int op = b0 & 0x0F;
            long len = b1 & 0x7F;
            if (len == 126) len = (readByte() << 8) | readByte();
            else if (len == 127) {
                len = 0;
                for (int i = 0; i < 8; i++) len = (len << 8) | readByte();
            }
            if (len > (64 << 20)) throw new IOException("Frame too large");
            if (buf.length < len) buf = new byte[(int) len];
            readFully(buf, (int) len);

            if (op == 0x8) break;
            if (op == 0x9) { send(0xA, buf, 0, (int) len); continue; }
            if (op == 0xA) continue;

            if (op != 0) { assembledOp = op; assembledLen = 0; }
            if (fin && op != 0) {
                deliver(l, op, buf, (int) len);
                continue;
            }
            if (assembled == null || assembled.length < assembledLen + len)
                assembled = java.util.Arrays.copyOf(assembled == null ? new byte[0] : assembled,
                        (int) Math.max(assembledLen + len, 1 << 20));
            System.arraycopy(buf, 0, assembled, assembledLen, (int) len);
            assembledLen += (int) len;
            if (fin) deliver(l, assembledOp, assembled, assembledLen);
        }
    }

    private void deliver(Listener l, int op, byte[] data, int len) {
        if (op == 0x1) l.onText(new String(data, 0, len, StandardCharsets.UTF_8));
        else if (op == 0x2) l.onBinary(data, len);
    }

    void sendText(String s) {
        byte[] b = s.getBytes(StandardCharsets.UTF_8);
        trySend(0x1, b, 0, b.length);
    }

    void sendBinary(byte[] b, int off, int len) { trySend(0x2, b, off, len); }

    private void trySend(int op, byte[] b, int off, int len) {
        try { send(op, b, off, len); } catch (IOException e) { close(); }
    }

    private void send(int op, byte[] b, int off, int len) throws IOException {
        if (closed) return;
        byte[] frame = new byte[14 + len];
        int p = 0;
        frame[p++] = (byte) (0x80 | op);
        if (len < 126) frame[p++] = (byte) (0x80 | len);
        else if (len < 65536) { frame[p++] = (byte) (0x80 | 126); frame[p++] = (byte) (len >> 8); frame[p++] = (byte) len; }
        else {
            frame[p++] = (byte) (0x80 | 127);
            for (int i = 7; i >= 0; i--) frame[p++] = (byte) (((long) len) >> (i * 8));
        }
        byte[] mask = new byte[4];
        random.nextBytes(mask);
        System.arraycopy(mask, 0, frame, p, 4);
        p += 4;
        for (int i = 0; i < len; i++) frame[p + i] = (byte) (b[off + i] ^ mask[i & 3]);
        synchronized (writeLock) {
            out.write(frame, 0, p + len);
            out.flush();
        }
    }

    void close() {
        closed = true;
        try { socket.close(); } catch (IOException ignored) { }
    }

    private int readByte() throws IOException {
        int c = in.read();
        if (c < 0) throw new IOException("Disconnected");
        return c;
    }

    private void readFully(byte[] b, int len) throws IOException {
        int got = 0;
        while (got < len) {
            int r = in.read(b, got, len - got);
            if (r < 0) throw new IOException("Disconnected");
            got += r;
        }
    }
}
