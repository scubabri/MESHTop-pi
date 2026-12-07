#include "app.hpp"

#include <cstdio>
#include <cstring>
#include <string>

static void usage() {
  std::fprintf(stderr,
               "meshtop-pi — MeshCore desk screen for a Raspberry Pi\n"
               "  --data DIR       settings, chats, map packs (default ~/.local/share/meshtop)\n"
               "  --listen ADDR    bind address (default 0.0.0.0, or the settings file)\n"
               "  --port N         TCP port (default 8787)\n"
               "  --web DIR        browser files (default: beside the program, or /usr/share/meshtop/web)\n"
               "  --demo           fake CoreScope traffic and a fake companion radio\n"
               "  --help\n");
}

int main(int argc, char **argv) {
  app::Options opt;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto need = [&](const char *flag) -> const char * {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "%s needs a value\n", flag);
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--help" || a == "-h") {
      usage();
      return 0;
    } else if (a == "--data") opt.dataDir = need("--data");
    else if (a == "--listen") opt.listen = need("--listen");
    else if (a == "--port") opt.port = std::atoi(need("--port"));
    else if (a == "--web") opt.webRoot = need("--web");
    else if (a == "--demo") opt.demo = true;
    else if (a.rfind("--listen=", 0) == 0) opt.listen = a.substr(9);
    else if (a.rfind("--data=", 0) == 0) opt.dataDir = a.substr(7);
    else if (a.rfind("--port=", 0) == 0) opt.port = std::atoi(a.c_str() + 7);
    else if (a.rfind("--web=", 0) == 0) opt.webRoot = a.substr(6);
    else {
      std::fprintf(stderr, "unknown argument %s\n", a.c_str());
      usage();
      return 2;
    }
  }
  return app::run(opt);
}
