#include <Cora/CoraVersion.h>
#include <Cora/Driver/Driver.h>

#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    // `--version` is handled here so the generated version header is the
    // single source of truth for the reported build identity. All other
    // arguments are forwarded to the driver unchanged.
    for (int index = 1; index < argc; ++index) {
        if (argv[index] != nullptr &&
            std::string_view(argv[index]) == "--version") {
            std::cout << "cora 0.1.0\n"
                      << "git_hash: " << cora::CORA_GIT_HASH << '\n'
                      << "build_config: " << cora::CORA_BUILD_CONFIG << '\n'
                      << "frontend_version_hash: "
                      << cora::CORA_FRONTEND_VERSION_HASH << '\n';
            return 0;
        }
    }

    cora::driver::Driver driver;
    return driver.run(argc, argv, std::cout, std::cerr);
}
