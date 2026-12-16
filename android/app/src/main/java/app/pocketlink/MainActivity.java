package app.pocketlink;

import org.libsdl.app.SDLActivity;

import android.app.PendingIntent;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.net.Uri;
import android.os.Build;
import android.provider.Settings;

import java.io.FileInputStream;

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

    /**
     * Installs a downloaded update APK through the system installer (src/update/Updater.cpp).
     * Returns null when the installer was started, otherwise a message for the user.
     */
    public String installApk(String path) {
        try {
            if (Build.VERSION.SDK_INT >= 26 && !getPackageManager().canRequestPackageInstalls()) {
                Intent i = new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                        Uri.parse("package:" + getPackageName()));
                i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                startActivity(i);
                return "Allow PocketLink to install updates, then tap Install now again";
            }
            PackageInstaller pi = getPackageManager().getPackageInstaller();
            PackageInstaller.SessionParams params =
                    new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
            params.setAppPackageName(getPackageName());
            int id = pi.createSession(params);
            try (PackageInstaller.Session s = pi.openSession(id)) {
                try (InputStream in = new FileInputStream(path);
                     OutputStream out = s.openWrite("pocketlink.apk", 0, -1)) {
                    byte[] buf = new byte[65536];
                    int n;
                    while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                    s.fsync(out);
                }
                Intent done = new Intent(this, InstallReceiver.class);
                int flags = PendingIntent.FLAG_UPDATE_CURRENT;
                if (Build.VERSION.SDK_INT >= 31) flags |= PendingIntent.FLAG_MUTABLE;
                PendingIntent pending = PendingIntent.getBroadcast(this, id, done, flags);
                s.commit(pending.getIntentSender());
            }
            return null;
        } catch (Exception e) {
            return "Installer failed: " + e.getMessage();
        }
    }

    /** The file's own name for a file picker content:// URI (null if unknown). */
    public static String displayName(String uri) {
        android.database.Cursor c = null;
        try {
            c = org.libsdl.app.SDL.getContext().getContentResolver().query(
                Uri.parse(uri), new String[] { android.provider.OpenableColumns.DISPLAY_NAME }, null, null, null);
            if (c != null && c.moveToFirst() && !c.isNull(0)) return c.getString(0);
        } catch (Exception e) {
            // fall through: the caller makes a name from the game itself
        } finally {
            if (c != null) c.close();
        }
        return null;
    }
}
