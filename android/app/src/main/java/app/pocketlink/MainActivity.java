package app.pocketlink;

import org.libsdl.app.SDLActivity;

public class MainActivity extends SDLActivity {
    // SDL3 is linked statically into libmain.so.
    @Override
    protected String[] getLibraries() {
        return new String[] { "main" };
    }
}
