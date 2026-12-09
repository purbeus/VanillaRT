add_rules("mode.debug", "mode.release")

add_repositories("levimc-repo https://github.com/LiteLDev/xmake-repo.git")

option("target_type")
    set_default("client")
    set_showmenu(true)
    set_values("server", "client")
option_end()

option("streamline_dir")
    set_default("$(projectdir)/../third_party/streamline")
    set_showmenu(true)
    set_description("Path to NVIDIA RTX Streamline SDK root directory")
option_end()

add_requires("levilamina", {configs = {target_type = get_config("target_type")}})
add_requires("levibuildscript")

if not has_config("vs_runtime") then
    set_runtimes("MD")
end

target("vanillart-mod")
    add_rules("@levibuildscript/linkrule")
    add_rules("@levibuildscript/modpacker", { modVersion = "0.1.0" })

    if is_plat("windows") then
        add_defines("NOMINMAX", "UNICODE", "_HAS_CXX23=1")
        set_exceptions("none") -- Required to avoid conflicts with /EHa

        add_cxflags(
            "/EHa", "/utf-8", "/W4", "/w44265", "/w44289", "/w44296",
            "/w45263", "/w44738", "/w45204"
        )
        add_cxflags(
            "-Wno-microsoft-cast", "-Wno-invalid-offsetof", "-Wno-c++2b-extensions",
            "-Wno-microsoft-include", "-Wno-overloaded-virtual", "-Wno-ignored-qualifiers",
            "-Wno-missing-field-initializers", "-Wno-potentially-evaluated-expression",
            "-Wno-pragma-system-header-outside-header",
            {tools = {"clang_cl"}}
        )
        set_toolchains("clang-cl")
        add_syslinks("d3d12", "dxgi", "dxguid", "d3dcompiler", "user32")
    end

    add_packages("levilamina")

    local sl_dir = get_config("streamline_dir")
    if sl_dir and os.isdir(sl_dir) then
        add_includedirs(path.join(sl_dir, "include"))
        add_defines("VANILLART_HAS_STREAMLINE=1")
    end

    -- Vendored MinHook (standalone D3D12/DXGI hooking independent of LeviLamina)
    add_includedirs("../third_party/minhook/include")
    add_files(
        "../third_party/minhook/src/buffer.c",
        "../third_party/minhook/src/hook.c",
        "../third_party/minhook/src/trampoline.c",
        "../third_party/minhook/src/hde/hde64.c",
        {cflags = {"-w", "-U_HAS_CXX23"}}
    )

    -- Vendored Dear ImGui v1.91.8 (in-game F8 D3D12 overlay)
    add_includedirs("../third_party/imgui", "../third_party/imgui/backends")
    add_files(
        "../third_party/imgui/imgui.cpp",
        "../third_party/imgui/imgui_draw.cpp",
        "../third_party/imgui/imgui_tables.cpp",
        "../third_party/imgui/imgui_widgets.cpp",
        "../third_party/imgui/backends/imgui_impl_win32.cpp",
        "../third_party/imgui/backends/imgui_impl_dx12.cpp",
        {cxflags = {"-w"}}
    )

    set_kind("shared")
    set_languages("c++20")
    set_symbols("debug")

    add_headerfiles("src/**.h", "src/**.hpp")
    add_files("src/**.cpp")
    remove_files("src/standalone/**.cpp")
    add_includedirs("src")

target("vanillart-standalone")
    if is_plat("windows") then
        add_defines("VANILLART_STANDALONE=1", "NOMINMAX", "UNICODE", "_HAS_CXX23=1")
        set_exceptions("none")

        add_cxflags(
            "/EHa", "/utf-8", "/W4", "/w44265", "/w44289", "/w44296",
            "/w45263", "/w44738", "/w45204"
        )
        add_cxflags(
            "-Wno-microsoft-cast", "-Wno-invalid-offsetof", "-Wno-c++2b-extensions",
            "-Wno-microsoft-include", "-Wno-overloaded-virtual", "-Wno-ignored-qualifiers",
            "-Wno-missing-field-initializers", "-Wno-potentially-evaluated-expression",
            "-Wno-pragma-system-header-outside-header",
            {tools = {"clang_cl"}}
        )
        set_toolchains("clang-cl")
        add_syslinks("d3d12", "dxgi", "dxguid", "d3dcompiler", "user32", "kernel32", "gdi32", "advapi32", "shell32", "ole32")
    end

    local sl_dir = get_config("streamline_dir")
    if sl_dir and os.isdir(sl_dir) then
        add_includedirs(path.join(sl_dir, "include"))
        add_defines("VANILLART_HAS_STREAMLINE=1")
    end

    add_includedirs("../third_party/minhook/include")
    add_files(
        "../third_party/minhook/src/buffer.c",
        "../third_party/minhook/src/hook.c",
        "../third_party/minhook/src/trampoline.c",
        "../third_party/minhook/src/hde/hde64.c",
        {cflags = {"-w", "-U_HAS_CXX23"}}
    )

    add_includedirs("../third_party/imgui", "../third_party/imgui/backends")
    add_files(
        "../third_party/imgui/imgui.cpp",
        "../third_party/imgui/imgui_draw.cpp",
        "../third_party/imgui/imgui_tables.cpp",
        "../third_party/imgui/imgui_widgets.cpp",
        "../third_party/imgui/backends/imgui_impl_win32.cpp",
        "../third_party/imgui/backends/imgui_impl_dx12.cpp",
        {cxflags = {"-w"}}
    )

    set_kind("shared")
    set_languages("c++20")
    set_symbols("debug")

    add_headerfiles("src/**.h", "src/**.hpp")
    add_files("src/**.cpp")
    remove_files("src/VanillaRTMod.cpp")
    add_includedirs("src")

target("vanillart-inject")
    set_kind("binary")
    set_languages("c++20")
    set_symbols("debug")
    if is_plat("windows") then
        add_defines("NOMINMAX", "UNICODE")
        set_toolchains("clang-cl")
        add_syslinks("kernel32", "advapi32", "user32", "shell32", "ole32")
    end
    add_files("../tools/vanillart-inject.cpp")
