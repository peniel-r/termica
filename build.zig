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
    const version: []const u8 = if (release) "0.3.1" else "0.3.1-dev";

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
    const c_flags: []const []const u8 = if (sanitize)
        &.{ "-std=c23", "-Wall", "-Wextra", "-pedantic", "-fsanitize=address", "-fno-omit-frame-pointer", "-g" }
    else
        &.{ "-std=c23", "-Wall", "-Wextra", "-pedantic" };
    exe.root_module.addCSourceFiles(.{ .files = &.{
        "src/main.c", "src/session.c", "src/input.c", "src/render.c", "src/image.c",
        "src/layout.c", "src/session_store.c", "src/mux_client.c", "src/mux_ipc.c",
        "src/mux_server.c", "src/mux_view.c", "src/mux_test.c",
        "src/chrome.c", "src/colors.c", "src/theme.c", "src/theme_gogh.c", "src/keys.c", "src/term.c", "src/pty.c",
        "src/embed.c", "src/console.c", "src/settings.c", "src/lua_engine.c", "src/lua_render.c",
        "src/lua_ui.c", "src/ui_layout.c", "src/ui_render.c", "src/ui_test.c", "src/fs_worker.c",
        "src/ipc.c", "src/copilot_poll.c", "src/statusbar.c", "src/resources.c", "src/resources_test.c", "src/font_lookup.c",
        "src/selftest.c", "src/clipboard.c", "src/config_watch.c", "src/config_test.c",
        "src/desktop_signal.c", "src/desktop_signal_test.c", "src/diagnostics.c", "src/diagnostics_test.c",
        "src/hyperlink.c", "src/hyperlink_test.c", "src/search.c", "src/search_test.c",
        "src/toast.c", "src/ui_settings.c", "src/glyph.c", "src/glyph_atlas_test.c", "src/git.c",
        "src/cava.c", "src/style.c", "src/glass.c", "src/glass_test.c", "src/panel.c",
        "src/geometry.c", "src/window.c",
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
        for ([_][]const u8{ "dwmapi", "comctl32", "shell32", "ole32", "dbghelp", "api-ms-win-core-winrt-l1-1-0", "api-ms-win-core-winrt-string-l1-1-0" }) |name|
            exe.root_module.linkSystemLibrary(name, .{});
        addWindowTest(b, graphics, target, optimize);
        const fonts = b.addConfigHeader(.{ .style = .{ .autoconf_at = b.path("src/fonts.rc.in") }, .include_path = "termica_fonts.rc" }, .{
            .TERMICA_FONT_DIR = normalized(b, b.root.joinString(b.allocator, "assets/fonts") catch @panic("OOM")),
        });
        addWindowsResource(b, exe, fonts.getOutputFile(), "termica_fonts.obj", &.{
            "assets/fonts/LilexNerdFont-Regular.ttf",
            "assets/fonts/LilexNerdFont-Bold.ttf",
            "assets/fonts/LilexNerdFont-Italic.ttf",
            "assets/fonts/LilexNerdFont-BoldItalic.ttf",
            "assets/fonts/SymbolsNerdFontMono-Regular.ttf",
        });
        const icon = b.addConfigHeader(.{ .style = .{ .autoconf_at = b.path("src/app.rc.in") }, .include_path = "termica_app.rc" }, .{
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
            "src/pty_posix.c", "src/pty_posix_test.c", "src/git_posix_test.c",
            "src/font_posix_test.c", "src/config_watch_posix_test.c", "src/hyperlink_posix_test.c",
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
            exe.root_module.addCSourceFile(.{ .file = b.path("src/desktop_signal_mac.m"), .flags = &.{"-fblocks"} });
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
    const fonts = b.addConfigHeader(.{ .style = .{ .autoconf_at = b.path("src/fonts.S.in") }, .include_path = "termica_fonts.S" }, .{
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
    test_exe.root_module.addCSourceFiles(.{ .files = &.{ "src/window_test.c", "src/window.c", "src/geometry.c", "src/panel.c" }, .flags = &.{ "-std=c23", "-Wall", "-Wextra", "-pedantic" } });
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
