package app.pocketlink;

import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.concurrent.ConcurrentLinkedQueue;

import javax.net.ssl.SSLSocket;
import javax.net.ssl.SSLSocketFactory;

/**
 * Minimal WebSocket client used by the native link cable code (src/net/WebSocket.cpp).
 * connect() blocks; a reader thread queues incoming messages for poll().
 * poll() returns the message with a leading byte: 1 = binary, 0 = text.
 */
public class LinkSocket {
    private Socket socket;
    private InputStream in;
    private OutputStream out;
    private final Object writeLock = new Object();
    private final ConcurrentLinkedQueue<byte[]> queue = new ConcurrentLinkedQueue<>();
    private final SecureRandom random = new SecureRandom();
    private volatile boolean open = false;
    private volatile String error = "";

    public String connect(String url) {
        try {
            URI uri = new URI(url);
            boolean secure = "wss".equalsIgnoreCase(uri.getScheme());
            String host = uri.getHost();
            int port = uri.getPort() > 0 ? uri.getPort() : (secure ? 443 : 80);
            String path = uri.getRawPath();
            if (path == null || path.isEmpty()) path = "/";
            if (uri.getRawQuery() != null) path += "?" + uri.getRawQuery();

            Socket s = new Socket();
            s.connect(new InetSocketAddress(host, port), 10000);
            if (secure) {
                // Layered over the connected socket with the host name, so SNI is sent
                // (Cloudflare needs it).
                SSLSocket ssl = (SSLSocket) ((SSLSocketFactory) SSLSocketFactory.getDefault())
                        .createSocket(s, host, port, true);
                // Hostname check: the default factory does not verify it by itself.
                javax.net.ssl.SSLParameters p = ssl.getSSLParameters();
                p.setEndpointIdentificationAlgorithm("HTTPS");
                ssl.setSSLParameters(p);
                ssl.startHandshake();
                s = ssl;
            }
            s.setTcpNoDelay(true);
            s.setSoTimeout(15000);
            socket = s;
            in = s.getInputStream();
            out = s.getOutputStream();

            byte[] keyBytes = new byte[16];
            random.nextBytes(keyBytes);
            String key = android.util.Base64.encodeToString(keyBytes, android.util.Base64.NO_WRAP);
            String hostHeader = (uri.getPort() > 0) ? host + ":" + port : host;
            String req = "GET " + path + " HTTP/1.1\r\n"
                    + "Host: " + hostHeader + "\r\n"
                    + "Upgrade: websocket\r\n"
                    + "Connection: Upgrade\r\n"
                    + "Sec-WebSocket-Key: " + key + "\r\n"
                    + "Sec-WebSocket-Version: 13\r\n"
                    + "User-Agent: PocketLink\r\n\r\n";
            out.write(req.getBytes(StandardCharsets.US_ASCII));
            out.flush();

            String status = readLine();
            if (status == null || !status.contains(" 101")) {
                // Read the rest of the reply: the server explains refusals in the body.
                close();
                return status == null ? "no reply from server" : "server refused: " + status;
            }
            String line;
            while ((line = readLine()) != null && !line.isEmpty()) { /* headers */ }
            s.setSoTimeout(0);
            open = true;
            Thread t = new Thread(this::readLoop, "LinkSocket");
            t.setDaemon(true);
            t.start();
            return null;
        } catch (Exception e) {
            close();
            return e.getMessage() != null ? e.getMessage() : e.toString();
        }
    }

    private String readLine() throws IOException {
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        int c;
        while ((c = in.read()) != -1) {
            if (c == '\n') break;
            if (c != '\r') b.write(c);
        }
        if (c == -1 && b.size() == 0) return null;
        return b.toString("US-ASCII");
    }

    private void readLoop() {
        DataInputStream din = new DataInputStream(in);
        ByteArrayOutputStream partial = new ByteArrayOutputStream();
        int partialOp = 0;
        try {
            while (open) {
                int b0 = din.readUnsignedByte();
                int b1 = din.readUnsignedByte();
                boolean fin = (b0 & 0x80) != 0;
                int op = b0 & 0x0f;
                long len = b1 & 0x7f;
                if (len == 126) len = din.readUnsignedShort();
                else if (len == 127) len = din.readLong();
                if (len < 0 || len > (16 << 20)) throw new IOException("message too large");
                byte[] mask = null;
                if ((b1 & 0x80) != 0) {
                    mask = new byte[4];
                    din.readFully(mask);
                }
                byte[] payload = new byte[(int) len];
                din.readFully(payload);
                if (mask != null) for (int i = 0; i < payload.length; i++) payload[i] ^= mask[i & 3];

                if (op == 0x8) {  // close
                    String reason = payload.length > 2
                            ? new String(payload, 2, payload.length - 2, StandardCharsets.UTF_8) : "";
                    error = reason.isEmpty() ? "connection closed" : reason;
                    break;
                } else if (op == 0x9) {  // ping
                    writeFrame(0xA, payload);
                } else if (op == 0xA) {  // pong
                } else if (op == 0x1 || op == 0x2 || op == 0x0) {
                    if (op != 0) {
                        partial.reset();
                        partialOp = op;
                    }
                    partial.write(payload);
                    if (fin) {
                        byte[] data = partial.toByteArray();
                        byte[] msg = new byte[data.length + 1];
                        msg[0] = (byte) (partialOp == 0x2 ? 1 : 0);
                        System.arraycopy(data, 0, msg, 1, data.length);
                        queue.add(msg);
                        partial.reset();
                    }
                }
            }
        } catch (Exception e) {
            if (open) error = "connection lost";
        }
        open = false;
        try { if (socket != null) socket.close(); } catch (IOException ignored) { }
    }

    private boolean writeFrame(int op, byte[] data) {
        try {
            ByteArrayOutputStream f = new ByteArrayOutputStream(data.length + 14);
            f.write(0x80 | op);
            if (data.length < 126) {
                f.write(0x80 | data.length);
            } else if (data.length < 65536) {
                f.write(0x80 | 126);
                f.write(data.length >> 8);
                f.write(data.length);
            } else {
                f.write(0x80 | 127);
                for (int i = 7; i >= 0; i--) f.write((int) (((long) data.length) >> (8 * i)));
            }
            byte[] mask = new byte[4];
            random.nextBytes(mask);
            f.write(mask);
            byte[] masked = new byte[data.length];
            for (int i = 0; i < data.length; i++) masked[i] = (byte) (data[i] ^ mask[i & 3]);
            f.write(masked);
            synchronized (writeLock) {
                out.write(f.toByteArray());
                out.flush();
            }
            return true;
        } catch (Exception e) {
            error = "connection lost";
            open = false;
            return false;
        }
    }

    public boolean send(byte[] data, boolean binary) {
        if (!open) return false;
        return writeFrame(binary ? 0x2 : 0x1, data);
    }

    public byte[] poll() {
        return queue.poll();
    }

    public boolean isOpen() {
        return open;
    }

    public String error() {
        return error;
    }

    public void close() {
        if (open) {
            writeFrame(0x8, new byte[] {0x03, (byte) 0xE8});
        }
        open = false;
        try { if (socket != null) socket.close(); } catch (IOException ignored) { }
    }
}
