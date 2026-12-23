const std = @import("std");
const builtin = @import("builtin");
const core = @import("build-support/core.zig");
const archive = @import("build-support/archive.zig");

pub fn build(b: *std.Build) !void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.option(std.lang.Optimize, "optimize", "Optimization mode (default: fast)") orelse .fast;
    const release = b.option(bool, "release", "Build release version without the -dev suffix") orelse false;
    const sanitize = b.option(bool, "sanitize", "Enable AddressSanitizer and undefined-behavior checks") orelse false;
    const bundle_conpty = b.option(bool, "bundle-conpty", "Bundle Microsoft's image-capable ConPTY on Windows") orelse true;
    const macos_sdk = b.option([]const u8, "macos-sdk", "macOS SDK root (otherwise discovered with xcrun)");
    const system_include = b.option([]const u8, "system-include-path", "Additional platform development headers");
    const system_library = b.option([]const u8, "system-library-path", "Additional platform library directory");
    const system_framework = b.option([]const u8, "system-framework-path", "Additional macOS framework directory");
    const asan_runtime = b.option([]const u8, "asan-runtime-path", "Target-compatible AddressSanitizer runtime directory");
    const asan_dll = b.option([]const u8, "asan-dll", "Windows AddressSanitizer runtime DLL");
    const os = target.result.os.tag;
    if (os != .windows and os != .linux and os != .macos) return error.UnsupportedOperatingSystem;
    if (os == .windows and target.result.cpu.arch != .x86_64 and target.result.cpu.arch != .aarch64)
        return error.UnsupportedWindowsArchitecture;
    // build.zig.zon is the single source of the version; a release bumps it.
    const base_version = @import("build.zig.zon").version;
    const version: []const u8 = if (release) base_version else base_version ++ "-dev";

    const graphics = b.dependency("graphics", .{
        .target = target,
        .optimize = optimize,
        .@"macos-sdk" = macos_sdk,
        .@"system-include-path" = system_include,
        .@"system-library-path" = system_library,
        .@"system-framework-path" = system_framework,
    });
    const exe = b.addExecutable(.{ .name = "termica", .root_module = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
        .sanitize_c = if (sanitize) .full else .off,
    }) });
    addSourceIncludes(b, exe.root_module);
    const c_flags: []const []const u8 = if (sanitize)
        &.{ "-std=c23", "-Wall", "-Wextra", "-pedantic", "-fsanitize=address", "-fno-omit-frame-pointer", "-g" }
    else
        &.{ "-std=c23", "-Wall", "-Wextra", "-pedantic" };
    exe.root_module.addCSourceFiles(.{ .files = &.{
        "src/app/main.c", "src/mux/session.c", "src/app/input.c", "src/ui/render.c", "src/term/image.c",
        "src/mux/layout.c", "src/mux/session_store.c", "src/mux/mux_client.c", "src/mux/mux_ipc.c",
        "src/mux/mux_server.c", "src/mux/mux_view.c", "src/mux/mux_test.c", "src/mux/closed_tabs.c", "src/mux/spawn_profile.c", "src/mux/spawn_profile_test.c", "src/mux/attention.c", "src/mux/attention_test.c", "src/term/program_status.c", "src/term/program_status_test.c", "src/term/export.c", "src/term/export_test.c", "src/app/scrollback_export.c",
        "src/app/close_guard.c", "src/app/close_guard_test.c", "src/app/doctor.c", "src/app/doctor_test.c", "src/app/drop.c",
        "src/ui/chrome.c", "src/ui/colors.c", "src/config/theme.c", "src/config/theme_gogh.c", "src/config/keys.c", "src/term/term.c", "src/term/pty.c", "src/term/serial.c", "src/term/serial_test.c",
        "src/app/embed.c", "src/platform/console.c", "src/config/settings.c", "src/scripting/lua_engine.c", "src/scripting/lua_render.c",
        "src/scripting/lua_ui.c", "src/scripting/lua_serial.c", "src/ui/ui_layout.c", "src/ui/ui_render.c", "src/ui/ui_test.c", "src/platform/fs_worker.c",
        "src/platform/ipc.c", "src/platform/json.c", "src/app/automation.c", "src/ui/palette.c", "src/ui/copy_motion.c", "src/ui/copy_motion_test.c", "src/term/pathlink.c", "src/term/blocks.c", "src/platform/sha256.c", "src/config/project.c", "src/config/project_test.c", "src/mux/layout_test.c", "src/ui/tab_style.c", "src/config/layout_presets.c", "src/term/pathlink_test.c", "src/app/palette_ui.c", "src/app/copy_mode.c", "src/app/blocks_ui.c", "src/app/project_ui.c", "src/app/tab_ui.c",
        "src/app/autosave.c", "src/mux/inbox.c", "src/app/inbox_ui.c", "src/term/cast.c", "src/term/redact.c", "src/app/dialogs.c", "src/app/recording.c", "src/app/pathlink_open.c", "src/ui/palette_test.c", "src/platform/copilot_poll.c", "src/ui/statusbar.c", "src/app/resources.c", "src/app/resources_test.c", "src/platform/font_lookup.c",
        "src/app/selftest.c", "src/platform/clipboard.c", "src/config/config_watch.c", "src/config/config_test.c",
        "src/platform/desktop_signal.c", "src/platform/desktop_signal_test.c", "src/platform/appearance.c", "src/platform/diagnostics.c", "src/platform/diagnostics_test.c",
        "src/term/hyperlink.c", "src/term/hyperlink_test.c", "src/term/search.c", "src/term/search_test.c",
        "src/term/paste_guard.c", "src/term/paste_guard_test.c", "src/term/command_risk.c", "src/mux/approvals.c", "src/mux/agent_ledger.c", "src/app/agent_ledger_store.c", "src/app/approvals_ui.c", "src/term/shell_path.c", "src/term/shell_path_test.c",
        "src/ui/toast.c", "src/ui/ui_settings.c", "src/config/i18n.c", "src/config/i18n_es.c", "src/ui/a11y.c", "src/platform/uia.c", "src/app/a11y_app.c", "src/app/update.c", "src/config/plugin.c", "src/app/plugin_cli.c", "src/app/policy_ui.c", "src/config/ssh_config.c", "src/mux/ssh_mux.c", "src/app/ssh_ui.c", "src/ui/glyph.c", "src/ui/glyph_atlas_test.c", "src/term/git.c",
        "src/ui/cava.c", "src/ui/style.c", "src/ui/glass.c", "src/ui/glass_test.c", "src/ui/panel.c",
        "src/ui/geometry.c", "src/ui/window.c", "src/ui/cursor_fx.c",
    }, .flags = c_flags });
    exe.root_module.addCMacro("TERMICA_VERSION", b.fmt("\"{s}\"", .{version}));
    exe.root_module.addCMacro("TERMICA_GENERATED_REVISION", "1");
    exe.root_module.addCMacro("TERMICA_HAS_PLUTOSVG", "1");
    exe.root_module.addCMacro("PLUTOSVG_BUILD_STATIC", "1");
    exe.root_module.addCMacro("PLUTOVG_BUILD_STATIC", "1");
    const revision = switch (b.runFallible(&.{ "git", "describe", "--always", "--dirty", "--abbrev=12" }, .{
        .cwd = .{ .path = b.root.toString(b.allocator) catch @panic("OOM") },
        .stderr_behavior = .ignore,
    })) {
        .success => |out| std.mem.trim(u8, out, &std.ascii.whitespace),
        else => "unknown",
    };
    exe.root_module.addConfigHeader(b.addConfigHeader(.{ .include_path = "termica_build_revision.h" }, .{
        .TERMICA_BUILD_REVISION = revision,
    }));
    for ([_][]const u8{ "SDL3", "SDL3_ttf", "plutosvg", "plutovg" }) |name|
        exe.root_module.linkLibrary(graphics.artifact(name));
    core.link(b, exe, target, optimize);
    if (sanitize) try @import("build-support/sanitize.zig").link(b, exe, target, asan_runtime, asan_dll);
    if (system_include) |path| exe.root_module.addSystemIncludePath(.{ .cwd_relative = path });
    if (system_library) |path| exe.root_module.addLibraryPath(.{ .cwd_relative = path });
    if (system_framework) |path| exe.root_module.addFrameworkPath(.{ .cwd_relative = path });

    if (os == .windows) {
        const sdk = b.lazyDependency("winrt_headers", .{}) orelse return;
        // Keep Zig's CRT/platform headers first; supplement its missing WinRT declarations.
        exe.root_module.addAfterIncludePath(sdk.path("mingw64/include"));
        b.installDirectory(.{
            .source_dir = sdk.path("mingw64/share/licenses/headers"),
            .install_dir = .prefix,
            .install_subdir = "licenses/mingw-w64-headers",
        });
        exe.subsystem = .windows;
        for ([_][]const u8{ "advapi32", "setupapi", "dwmapi", "comctl32", "shell32", "ole32", "oleaut32", "uiautomationcore", "winhttp", "bcrypt", "dbghelp", "api-ms-win-core-winrt-l1-1-0", "api-ms-win-core-winrt-string-l1-1-0" }) |name|
            exe.root_module.linkSystemLibrary(name, .{});
        addWindowTest(b, graphics, target, optimize);
        const fonts = b.addConfigHeader(.{ .style = .{ .autoconf_at = b.path("src/app/fonts.rc.in") }, .include_path = "termica_fonts.rc" }, .{
            .TERMICA_FONT_DIR = normalized(b, b.root.joinString(b.allocator, "assets/fonts") catch @panic("OOM")),
        });
        addWindowsResource(b, exe, fonts.getOutputFile(), "termica_fonts.obj", &.{
            "assets/fonts/LilexNerdFont-Regular.ttf",
            "assets/fonts/LilexNerdFont-Bold.ttf",
            "assets/fonts/LilexNerdFont-Italic.ttf",
            "assets/fonts/LilexNerdFont-BoldItalic.ttf",
            "assets/fonts/SymbolsNerdFontMono-Regular.ttf",
        });
        const icon = b.addConfigHeader(.{ .style = .{ .autoconf_at = b.path("src/app/app.rc.in") }, .include_path = "termica_app.rc" }, .{
            .TERMICA_ICON_DIR = normalized(b, b.root.joinString(b.allocator, "assets/icons") catch @panic("OOM")),
        });
        addWindowsResource(b, exe, icon.getOutputFile(), "termica_app.obj", &.{"assets/icons/termica.ico"});
        const ghostty = switch (target.result.cpu.arch) {
            .x86_64 => b.lazyDependency("ghostty_windows_x64", .{}),
            .aarch64 => b.lazyDependency("ghostty_windows_arm64", .{}),
            else => unreachable,
        } orelse return;
        exe.root_module.addIncludePath(ghostty.path("include"));
        exe.root_module.addObjectFile(ghostty.path("lib/ghostty-vt.lib"));
        installBin(b, ghostty.path("bin/ghostty-vt.dll"), "ghostty-vt.dll");
        if (!release) installBin(b, ghostty.path("bin/ghostty-vt.pdb"), "ghostty-vt.pdb");
        installFile(b, ghostty.path("LICENSE"), "licenses/libghostty-vt.txt");
        if (bundle_conpty) bundleConpty(b, target.result.cpu.arch);
    } else {
        exe.root_module.addCSourceFiles(.{ .files = &.{
            "src/term/pty_posix.c", "src/term/pty_posix_test.c", "src/term/git_posix_test.c",
            "src/platform/font_posix_test.c", "src/config/config_watch_posix_test.c", "src/term/hyperlink_posix_test.c",
        }, .flags = c_flags });
        const ghostty = b.lazyDependency("ghostty", .{
            .target = target,
            .optimize = optimize,
            .@"emit-lib-vt" = true,
            .@"emit-exe" = false,
            .@"emit-docs" = false,
        }) orelse return;
        exe.root_module.linkLibrary(ghostty.artifact("ghostty-vt-static"));
        exe.root_module.addIncludePath(ghostty.path("include"));
        installFile(b, ghostty.path("LICENSE"), "licenses/libghostty-vt.txt");
        exe.root_module.linkSystemLibrary("pthread", .{});
        addFontsAssembly(b, exe, target);
        if (os == .macos) {
            const sdk = macos_sdk orelse if (builtin.os.tag == .macos)
                std.mem.trim(u8, b.run(&.{ "xcrun", "--sdk", "macosx", "--show-sdk-path" }), &std.ascii.whitespace)
            else return error.MacOSSDKRequired;
            exe.root_module.addSystemIncludePath(.{ .cwd_relative = b.pathJoin(&.{ sdk, "usr/include" }) });
            exe.root_module.addLibraryPath(.{ .cwd_relative = b.pathJoin(&.{ sdk, "usr/lib" }) });
            exe.root_module.addFrameworkPath(.{ .cwd_relative = b.pathJoin(&.{ sdk, "System/Library/Frameworks" }) });
            exe.root_module.addCSourceFile(.{ .file = b.path("src/platform/desktop_signal_mac.m"), .flags = &.{"-fblocks"} });
            for ([_][]const u8{ "Cocoa", "UserNotifications", "CoreText", "CoreFoundation" }) |name|
                exe.root_module.linkFramework(name, .{});
            const info = b.addWriteFiles().add("Info.plist", b.fmt(
                \\<?xml version="1.0" encoding="UTF-8"?>
                \\<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
                \\<plist version="1.0"><dict><key>CFBundleIdentifier</key><string>org.termica.terminal</string><key>CFBundleName</key><string>Termica</string><key>CFBundleExecutable</key><string>termica</string><key>CFBundlePackageType</key><string>APPL</string><key>CFBundleShortVersionString</key><string>{s}</string></dict></plist>
            , .{version}));
            installFile(b, info, "Termica.app/Contents/Info.plist");
            installFile(b, exe.getEmittedBin(), "Termica.app/Contents/MacOS/termica");
        } else {
            exe.root_module.linkSystemLibrary("util", .{});
            exe.root_module.linkSystemLibrary("fontconfig", .{ .use_pkg_config = .force });
            exe.root_module.linkSystemLibrary("gio-2.0", .{ .use_pkg_config = .force });
        }
    }

    b.installArtifact(exe);
    const metadata = b.addWriteFiles();
    installBin(b, metadata.add("VERSION", b.fmt("{s}\n", .{version})), "VERSION");
    installBin(b, metadata.add("ARCH", b.fmt("{s}\n", .{@tagName(target.result.cpu.arch)})), "ARCH");
    if (os == .windows) installBin(b, b.path("scripts/install.ps1"), "install.ps1");
    for ([_][]const u8{ "README.md", "LICENSE", "THIRD_PARTY_NOTICES.md" }) |path| installBin(b, b.path(path), path);
    installFile(b, b.path("assets/licenses/Lua.txt"), "licenses/Lua.txt");
    installFile(b, b.path("assets/fonts/LICENSE.txt"), "licenses/fonts.txt");
    installFile(b, b.path("examples/termica.lua"), "termica.lua");
    installFile(b, b.path("examples/statusbar.toml"), "statusbar.toml");
    installFile(b, b.path("examples/top_bar.toml"), "top_bar.toml");
    b.installDirectory(.{
        .source_dir = b.path("examples"),
        .install_dir = .prefix,
        .install_subdir = "examples",
    });
    b.installDirectory(.{
        .source_dir = b.path("integrations"),
        .install_dir = .prefix,
        .install_subdir = "integrations",
    });
    // IP-302: the Spanish catalog and the template for new translations.
    b.installDirectory(.{
        .source_dir = b.path("locales"),
        .install_dir = .prefix,
        .install_subdir = "locales",
    });
    // Shell integration scripts, dot-sourced from the user's profile.
    b.installDirectory(.{
        .source_dir = b.path("shell"),
        .install_dir = .prefix,
        .install_subdir = "shell",
    });
    @import("graphics").installLicenses(b, graphics);

    const installed_exe: std.Build.LazyPath = .{ .relative = .{
        .base = if (os == .macos) .install_prefix else .install_bin,
        .sub_path = if (os == .macos) "Termica.app/Contents/MacOS/termica" else if (os == .windows) "termica.exe" else "termica",
    } };
    const run = std.Build.Step.Run.create(b, "run termica");
    run.addFileArg(installed_exe);
    run.step.dependOn(b.getInstallStep());
    run.addPassthruArgs();
    b.step("run", "Build and run Termica (arguments after --)").dependOn(&run.step);
    const test_run = std.Build.Step.Run.create(b, "run termica selftests");
    test_run.addFileArg(installed_exe);
    test_run.addArg("--selftest");
    test_run.step.dependOn(b.getInstallStep());
    test_run.setCwd(.{ .relative = .{
        .base = if (os == .macos) .install_prefix else .install_bin,
        .sub_path = if (os == .macos) "Termica.app/Contents/MacOS" else "",
    } });
    b.step("test", "Build and run the existing application selftests").dependOn(&test_run.step);
}

fn installBin(b: *std.Build, source: std.Build.LazyPath, name: []const u8) void {
    b.getInstallStep().dependOn(&b.addInstallBinFile(source, name).step);
}

fn installFile(b: *std.Build, source: std.Build.LazyPath, name: []const u8) void {
    b.getInstallStep().dependOn(&b.addInstallFile(source, name).step);
}

fn normalized(b: *std.Build, path: []const u8) []const u8 {
    const out = b.allocator.dupe(u8, path) catch @panic("OOM");
    std.mem.replaceScalar(u8, out, '\\', '/');
    return out;
}

fn bundleConpty(b: *std.Build, arch: std.Target.Cpu.Arch) void {
    // NuGet's .nupkg MIME type is not recognized by Zig's package manager.
    const pin = @import("build.zig.zon").archives.conpty;
    const unpacked = archive.fetch(b, pin.url, pin.sha256, .zip, "conpty");
    const runtime_arch: []const u8 = if (arch == .aarch64) "arm64" else "x64";
    installBin(b, unpacked.path(b, b.fmt("runtimes/win-{s}/native/conpty.dll", .{runtime_arch})), "conpty.dll");
    installBin(b, unpacked.path(b, b.fmt("build/native/runtimes/{s}/OpenConsole.exe", .{runtime_arch})), "OpenConsole.exe");
}

fn addFontsAssembly(b: *std.Build, exe: *std.Build.Step.Compile, target: std.Build.ResolvedTarget) void {
    const fonts = b.addConfigHeader(.{ .style = .{ .autoconf_at = b.path("src/app/fonts.S.in") }, .include_path = "termica_fonts.S" }, .{
        .TERMICA_FONT_DIR = normalized(b, b.root.joinString(b.allocator, "assets/fonts") catch @panic("OOM")),
    });
    const assemble = b.addSystemCommand(&.{ b.graph.zig_exe, "cc", "-c", "-target", target.query.zigTriple(b.allocator) catch @panic("OOM"), "-x", "assembler-with-cpp" });
    assemble.addFileArg(fonts.getOutputFile());
    for ([_][]const u8{ "LilexNerdFont-Regular.ttf", "LilexNerdFont-Bold.ttf", "LilexNerdFont-Italic.ttf", "LilexNerdFont-BoldItalic.ttf", "SymbolsNerdFontMono-Regular.ttf" }) |name|
        assemble.addFileInput(b.path(b.fmt("assets/fonts/{s}", .{name})));
    assemble.addArg("-o");
    exe.root_module.addObjectFile(assemble.addOutputFileArg("termica_fonts.o"));
}

fn addWindowTest(b: *std.Build, graphics: *std.Build.Dependency, target: std.Build.ResolvedTarget, optimize: std.lang.Optimize) void {
    const test_exe = b.addExecutable(.{ .name = "termica_window_test", .root_module = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
    }) });
    addSourceIncludes(b, test_exe.root_module);
    test_exe.root_module.addCSourceFiles(.{ .files = &.{ "src/ui/window_test.c", "src/ui/window.c", "src/ui/geometry.c", "src/ui/panel.c" }, .flags = &.{ "-std=c23", "-Wall", "-Wextra", "-pedantic" } });
    test_exe.root_module.linkLibrary(graphics.artifact("SDL3"));
    test_exe.root_module.linkSystemLibrary("dwmapi", .{});
    test_exe.root_module.linkSystemLibrary("comctl32", .{});
    const run = b.addRunArtifact(test_exe);
    b.step("window-test", "Build and run the Windows window-level tests").dependOn(&run.step);
}

fn addWindowsResource(b: *std.Build, exe: *std.Build.Step.Compile, source: std.Build.LazyPath, output_name: []const u8, assets: []const []const u8) void {
    // The integrated resource compiler fails on Windows in Zig 0.17.1;
    // standalone `zig rc` compiles the same input correctly.
    const arch = exe.root_module.resolved_target.?.result.cpu.arch;
    const resource = b.addSystemCommand(&.{ b.graph.zig_exe, "rc", "/:auto-includes", "gnu", "/:output-format", "coff", "/:target", @tagName(arch), "/fo" });
    const object = resource.addOutputFileArg(output_name);
    resource.addFileArg(source);
    for (assets) |path| resource.addFileInput(b.path(path));
    exe.root_module.addObjectFile(object);
}

/// Each folder under src/ is a module; headers are included by bare name, so
/// every module directory is on the include path.
fn addSourceIncludes(b: *std.Build, module: *std.Build.Module) void {
    const dirs = [_][]const u8{ "app", "config", "mux", "platform", "scripting", "term", "ui" };
    inline for (dirs) |dir| module.addIncludePath(b.path("src/" ++ dir));
}