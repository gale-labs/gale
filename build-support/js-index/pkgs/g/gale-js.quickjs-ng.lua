-- Engine only: quickjs-libc would add host I/O to the plugin runtime.
package = {
    spec = "1",
    namespace = "gale-js",
    name = "quickjs-ng",
    description = "QuickJS-ng for gale (engine only)",
    licenses = {"MIT", "Unicode-3.0"},
    repo = "https://github.com/quickjs-ng/quickjs",
    type = "package",
    xpm = {
        linux = { ["0.18.0"] = {
            url = "https://github.com/quickjs-ng/quickjs/archive/refs/tags/v0.18.0.tar.gz",
            sha256 = "28bcd89aa3683fd2a946537e5ce3f11cc46b5cbf3383c7561aaef3df5ff9f1dd",
        } },
        macosx = { ["0.18.0"] = {
            url = "https://github.com/quickjs-ng/quickjs/archive/refs/tags/v0.18.0.tar.gz",
            sha256 = "28bcd89aa3683fd2a946537e5ce3f11cc46b5cbf3383c7561aaef3df5ff9f1dd",
        } },
        windows = { ["0.18.0"] = {
            url = "https://github.com/quickjs-ng/quickjs/archive/refs/tags/v0.18.0.tar.gz",
            sha256 = "28bcd89aa3683fd2a946537e5ce3f11cc46b5cbf3383c7561aaef3df5ff9f1dd",
        } },
    },
    mcpp = {
        language = "c++23",
        import_std = false,
        c_standard = "c11",
        include_dirs = {"quickjs-0.18.0/mcpp/include"},
        cflags = {"-std=gnu11", "-funsigned-char", "-D_GNU_SOURCE", "-DQUICKJS_NG_BUILD",
                  "-D_CRT_SECURE_NO_WARNINGS", "-D_CRT_NONSTDC_NO_DEPRECATE"},
        sources = {"*/dtoa.c", "*/libregexp.c", "*/libunicode.c", "*/quickjs.c"},
        generated_files = {
            ["quickjs-0.18.0/mcpp/include/quickjs.h"] = '#include "../../quickjs.h"\n',
        },
        linux = { ldflags = {"-lm", "-lpthread"} },
        macosx = { ldflags = {"-lm"} },
        targets = { ["quickjs-ng"] = { kind = "lib" } },
        deps = {},
    },
}
