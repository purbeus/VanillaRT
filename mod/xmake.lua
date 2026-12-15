add_rules("mode.debug", "mode.release")

option("with_legacy")
    set_default(false)
    set_showmenu(true)
    set_description("Build legacy LeviLamina/Arke 1.26.60.05 vanillart-mod target")
option_end()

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

if has_config("with_legacy") then
    add_repositories("levimc-repo https://github.com/LiteLDev/xmake-repo.git")
    add_requires("levilamina", {configs = {target_type = get_config("target_type")}})
    add_requires("levibuildscript")
end

if not has_config("vs_runtime") then
    set_runtimes("MD")
end

-- ============================================================================
-- Custom Rule: ABI Guard + Incremental HLSL -> build/generated/dxil/ Compilation
-- ============================================================================
rule("vanillart.dxil")
    before_build(function (target)
        local mod_dir  = os.projectdir()
        local repo_dir = path.directory(mod_dir)
        local shader_dir = path.join(mod_dir, "shaders")
        local out_dxil_dir = path.join(repo_dir, "build", "generated", "dxil", "dxr")
        os.mkdir(out_dxil_dir)

        -- 1. Automated C++/HLSL ABI Guard
        local abi_script = path.join(repo_dir, "tools", "check_abi.py")
        if os.isfile(abi_script) then
            local py = os.getenv("PYTHON") or "python"
            os.vrunv(py, {abi_script})
        end

        -- 2. Auto-discover dxc.exe
        local dxc = nil
        local candidates = {
            "C:\\VulkanSDK\\1.4.363.0\\Bin\\dxc.exe",
        }
        local vk_sdk = os.getenv("VULKAN_SDK")
        if vk_sdk and #vk_sdk > 0 then
            table.insert(candidates, path.join(vk_sdk, "Bin", "dxc.exe"))
        end
        for _, c in ipairs(candidates) do
            if os.isfile(c) then
                dxc = c
                break
            end
        end
        if not dxc then
            import("lib.detect.find_program")
            dxc = find_program("dxc")
        end
        if not dxc then
            local kits = os.files("C:\\Program Files (x86)\\Windows Kits\\10\\bin\\*\\x64\\dxc.exe")
            if kits and #kits > 0 then
                table.sort(kits)
                dxc = kits[#kits]
            end
        end
        if not dxc then
            raise("dxc.exe not found! Install Vulkan SDK or Windows 10/11 SDK.")
        end

        -- 3. Track latest mtime of all .hlsli headers in mod/shaders/
        local max_hlsli_mtime = 0
        for _, inc in ipairs(os.files(path.join(shader_dir, "*.hlsli"))) do
            local mt = os.mtime(inc)
            if mt > max_hlsli_mtime then
                max_hlsli_mtime = mt
            end
        end

        -- 4. Shader manifest: { hlsl_file, entry, profile, out_header, var_name }
        local shaders = {
            { "final_post.hlsl",                 "CSFinalPost",       "cs_6_5", "FinalPostDXIL.h",                   "kFinalPostDXIL" },
            { "final_post.hlsl",                 "CSBloomPrefilter",  "cs_6_5", "BloomPrefilterDXIL.h",              "kBloomPrefilterDXIL" },
            { "final_post.hlsl",                 "CSBloomDownsample", "cs_6_5", "BloomDownsampleDXIL.h",             "kBloomDownsampleDXIL" },
            { "final_post.hlsl",                 "CSBloomUpsample",   "cs_6_5", "BloomUpsampleDXIL.h",               "kBloomUpsampleDXIL" },
            { "hdr_blit.hlsl",                   "VSMain",            "vs_6_0", "HdrBlitVSDXIL.h",                   "kHdrBlitVSDXIL" },
            { "hdr_blit.hlsl",                   "PSMain",            "ps_6_0", "HdrBlitPSDXIL.h",                   "kHdrBlitPSDXIL" },
            { "gbuffer_downsample.hlsl",         "CSMain",            "cs_6_5", "GBufferDownsampleDXIL.h",           "kGBufferDownsampleDXIL" },
            { "emitter_sort.hlsl",               "CSMortonCodes",     "cs_6_5", "EmitterMortonDXIL.h",               "kEmitterMortonDXIL" },
            { "emitter_sort.hlsl",               "CSBitonicSort",     "cs_6_5", "EmitterSortDXIL.h",                 "kEmitterSortDXIL" },
            { "emitter_sort.hlsl",               "CSBitonicSortLocal","cs_6_5", "EmitterSortLocalDXIL.h",            "kEmitterSortLocalDXIL" },
            { "light_tree_build.hlsl",           "CSInitLeaves",      "cs_6_5", "LightTreeInitDXIL.h",               "kLightTreeInitDXIL" },
            { "light_tree_build.hlsl",           "CSReduceLevel",     "cs_6_5", "LightTreeReduceDXIL.h",             "kLightTreeReduceDXIL" },
            { "light_tree_build.hlsl",           "CSBuildTop4Grid",   "cs_6_5", "LightTreeTop4DXIL.h",               "kLightTreeTop4DXIL" },
            { "gbuffer_rd_unpack.hlsl",          "CSMain",            "cs_6_5", "RenderDragonUnpackDXIL.h",          "kRenderDragonUnpackDXIL" },
            { "gbuffer_rd_translucent_unpack.hlsl","CSMain",          "cs_6_5", "RenderDragonTranslucentUnpackDXIL.h","kRenderDragonTranslucentUnpackDXIL" },
            { "composite.hlsl",                  "CSComposite",       "cs_6_5", "CompositeDXIL.h",                   "kCompositeDXIL" },
            { "indirect_spec.hlsl",              "CSIndirectAndSpec", "cs_6_5", "IndirectSpecDXIL.h",                "kIndirectSpecDXIL" },
            { "volumetrics.hlsl",                "CSVolumetrics",     "cs_6_5", "VolumetricsDXIL.h",                 "kVolumetricsDXIL" },
            { "translucent_composite.hlsl",      "CSTranslucent",     "cs_6_5", "TranslucentCompositeDXIL.h",        "kTranslucentCompositeDXIL" },
            { "glass_composite.hlsl",            "CSGlassComposite",  "cs_6_5", "GlassCompositeDXIL.h",              "kGlassCompositeDXIL" },
            { "texel_resolve.hlsl",              "CSResolve",         "cs_6_5", "TexelResolveDXIL.h",                "kTexelResolveDXIL" },
            { "texel_trace.hlsl",                "CSTrace",           "cs_6_5", "TexelTraceDXIL.h",                  "kTexelTraceDXIL" },
            { "texel_visibility.hlsl",           "CSClearWorkMeta",   "cs_6_5", "TexelClearMetaDXIL.h",              "kTexelClearMetaDXIL" },
            { "texel_visibility.hlsl",           "CSBuildTraceArgs",  "cs_6_5", "TexelBuildArgsDXIL.h",              "kTexelBuildArgsDXIL" },
            { "texel_visibility.hlsl",           "CSVisibility",      "cs_6_5", "TexelVisibilityDXIL.h",             "kTexelVisibilityDXIL" },
            { "actor_skin.hlsl",                 "CSActorSkin",       "cs_6_5", "ActorSkinDXIL.h",                   "kActorSkinDXIL" },
            { "rd_neutral_volume.hlsl",          "CSNeutralVolume",   "cs_6_5", "RdNeutralVolumeDXIL.h",             "kRdNeutralVolumeDXIL" },
            { "rd_neutral_exposure.hlsl",        "CSNeutralExposure", "cs_6_5", "RdNeutralExposureDXIL.h",           "kRdNeutralExposureDXIL" },
            { "beacon_beam_opaque_ps.hlsl",      "main",              "ps_6_3", "BeaconBeamOpaqueDXIL.h",            "kBeaconBeamOpaqueDXIL" },
            { "beacon_beam_transparent_ps.hlsl", "main",              "ps_6_3", "BeaconBeamTransparentDXIL.h",       "kBeaconBeamTransparentDXIL" },
        }

        local compiled = 0
        for _, s in ipairs(shaders) do
            local src_path = path.join(shader_dir, s[1])
            local out_path = path.join(out_dxil_dir, s[4])
            local need_build = not os.isfile(out_path)
            if not need_build then
                local out_mt = os.mtime(out_path)
                local src_mt = os.mtime(src_path)
                if src_mt > out_mt or max_hlsli_mtime > out_mt then
                    need_build = true
                end
            end
            if need_build then
                os.vrunv(dxc, {
                    "-T", s[3],
                    "-E", s[2],
                    "-WX", "-O3",
                    "-I", shader_dir,
                    "-Fh", out_path,
                    "-Vn", s[5],
                    src_path
                })
                compiled = compiled + 1
            end
        end
        if compiled > 0 then
            print("[DXIL] Compiled %d/%d shaders into %s", compiled, #shaders, out_dxil_dir)
        end
    end)
rule_end()

if has_config("with_legacy") then
    target("vanillart-mod")
        add_rules("vanillart.dxil")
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
        add_files("src/**.cpp", "../legacy/VanillaRTMod.cpp")
        remove_files("src/standalone/**.cpp")
        add_includedirs("src", "../build/generated/dxil")
    target_end()
end

target("vanillart-standalone")
    add_rules("vanillart.dxil")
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
        add_syslinks("d3d12", "dxgi", "dxguid", "d3dcompiler", "user32", "kernel32", "gdi32", "advapi32", "shell32", "ole32", "windowscodecs")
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
    add_includedirs("src", "../build/generated/dxil")
target_end()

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
target_end()

target("vibrantpt-launcher")
    set_kind("binary")
    set_basename("VibrantPT-Launcher")
    set_languages("c++20")
    set_symbols("debug")
    if is_plat("windows") then
        add_defines("NOMINMAX", "UNICODE", "_UNICODE")
        set_toolchains("clang-cl")
        add_ldflags("/SUBSYSTEM:WINDOWS", {force = true})
        add_syslinks("user32", "gdi32", "comctl32", "shell32", "advapi32", "ole32", "version", "kernel32")
    end
    add_files("../tools/VibrantPTLauncher.cpp")
target_end()
