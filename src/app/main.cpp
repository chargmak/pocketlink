#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "app/App.h"

int main(int argc, char** argv) {
    pl::App app;
    if (!app.init(argc, argv)) return 1;
    app.run();
    app.shutdown();
    return app.exitCode();
}
