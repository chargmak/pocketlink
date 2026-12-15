package app.pocketlink;

import org.libsdl.app.SDLActivity;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

public class MainActivity extends SDLActivity {
    // SDL3 is linked statically into libmain.so.
    @Override
    protected String[] getLibraries() {
        return new String[] { "main" };
    }

    /**
     * Blocking HTTP(S) request used by the native sync/update code (src/net/Http.cpp).
     * Returns { Integer status, byte[] body, String[] headerPairs, String error }.
     */
    public static Object[] httpRequest(String method, String url, String[] headers, byte[] body, int timeoutSeconds) {
        HttpURLConnection c = null;
        try {
            c = (HttpURLConnection) new URL(url).openConnection();
            c.setRequestMethod(method);
            c.setConnectTimeout(timeoutSeconds * 1000);
            c.setReadTimeout(timeoutSeconds * 1000);
            c.setRequestProperty("User-Agent", "PocketLink/1");
            for (int i = 0; headers != null && i + 1 < headers.length; i += 2) {
                c.setRequestProperty(headers[i], headers[i + 1]);
            }
            if (body != null || "PUT".equals(method) || "POST".equals(method)) {
                byte[] b = body != null ? body : new byte[0];
                c.setDoOutput(true);
                c.setFixedLengthStreamingMode(b.length);
                try (OutputStream os = c.getOutputStream()) {
                    os.write(b);
                }
            }
            int status = c.getResponseCode();
            InputStream in = status >= 400 ? c.getErrorStream() : c.getInputStream();
            byte[] data = new byte[0];
            if (in != null) {
                ByteArrayOutputStream bos = new ByteArrayOutputStream();
                byte[] buf = new byte[16384];
                int n;
                while ((n = in.read(buf)) > 0) bos.write(buf, 0, n);
                in.close();
                data = bos.toByteArray();
            }
            List<String> pairs = new ArrayList<>();
            for (Map.Entry<String, List<String>> e : c.getHeaderFields().entrySet()) {
                if (e.getKey() == null || e.getValue().isEmpty()) continue;
                pairs.add(e.getKey());
                pairs.add(e.getValue().get(0));
            }
            return new Object[] { status, data, pairs.toArray(new String[0]), null };
        } catch (Exception e) {
            return new Object[] { 0, null, new String[0], e.toString() };
        } finally {
            if (c != null) c.disconnect();
        }
    }
}
