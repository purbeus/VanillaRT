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
        add_syslinks("d3d12", "dxgi", "dxguid", "user32")
    end

    add_packages("levilamina")

    local sl_dir = get_config("streamline_dir")
    if sl_dir and os.isdir(sl_dir) then
        add_includedirs(path.join(sl_dir, "include"))
        add_defines("VANILLART_HAS_STREAMLINE=1")
    end

    set_kind("shared")
    set_languages("c++20")
    set_symbols("debug")

    add_headerfiles("src/**.h", "src/**.hpp")
    add_files("src/**.cpp")
    add_includedirs("src")
