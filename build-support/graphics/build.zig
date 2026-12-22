const std = @import("std");
const linux = @import("src/linux.zig");
const windows = @import("src/windows.zig");
const macos = @import("src/macos.zig");

pub const flags = &.{ "-fno-strict-aliasing", "-fvisibility=hidden", "-DUSING_GENERATED_CONFIG_H" };

pub const SystemPaths = struct {
    include: ?std.Build.LazyPath = null,
    framework: ?std.Build.LazyPath = null,
    library: ?std.Build.LazyPath = null,

    fn apply(paths: SystemPaths, lib: *std.Build.Step.Compile) void {
        if (paths.include) |p| lib.root_module.addSystemIncludePath(p);
        if (paths.framework) |p| lib.root_module.addSystemFrameworkPath(p);
        if (paths.library) |p| lib.root_module.addLibraryPath(p);
    }
};

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});
    const paths = systemPaths(b, target);

    const sdl_source = b.dependency("sdl", .{});
    const sdl = library(b, "SDL3", target, optimize);
    sdl.version = .{ .major = 0, .minor = 4, .patch = 20 };
    sdl.root_module.addCMacro("SDL_STATIC_LIB", "1");
    sdl.root_module.addCMacro("SDL_VENDOR_INFO", "\"Termica native Zig build\"");
    sdl.root_module.addIncludePath(sdl_source.path("include"));
    sdl.root_module.addIncludePath(sdl_source.path("src"));
    sdl.root_module.addIncludePath(sdl_source.path("src/video/khronos"));
    sdl.root_module.addCSourceFiles(.{
        .root = sdl_source.path("src"),
        .files = &@import("src/sdl.zon").generic,
        .flags = flags,
    });
    const config = b.addConfigHeader(.{
        .style = .{ .cmake = sdl_source.path("include/build_config/SDL_build_config.h.cmake") },
        .include_path = "SDL_build_config.h",
    }, .{
        .SDL_AUDIO_DRIVER_DUMMY = true,
        .SDL_AUDIO_DRIVER_DISK = true,
        .SDL_VIDEO_DRIVER_DUMMY = true,
        .SDL_VIDEO_DRIVER_OFFSCREEN = true,
        .SDL_DEFAULT_ASSERT_LEVEL_CONFIGURED = true,
        .SDL_DEFAULT_ASSERT_LEVEL = @as(u2, switch (optimize) {
            .Debug, .ReleaseSafe => 2,
            .ReleaseSmall, .ReleaseFast => 1,
        }),
    });
    sdl.root_module.addConfigHeader(config);
    paths.apply(sdl);
    switch (target.result.os.tag) {
        .windows => windows.build(b, target.result, sdl, config),
        .linux => {
            if (target.result.abi.isAndroid()) @panic("Termica graphics supports desktop Linux, Windows and macOS");
            linux.build(b, target.result, sdl, config);
            sdl.root_module.linkSystemLibrary("m", .{});
            sdl.root_module.linkSystemLibrary("dl", .{});
            sdl.root_module.linkSystemLibrary("pthread", .{});
        },
        .macos => macos.build(b, target.result, sdl, config, paths),
        else => @panic("Termica graphics supports desktop Linux, Windows and macOS"),
    }
    sdl.installHeadersDirectory(sdl_source.path("include/SDL3"), "SDL3", .{});
    b.installArtifact(sdl);

    // FreeType's PNG decoder and system zlib backend are enabled on every platform,
    // including Windows: bitmap emoji must not depend on the host's font format.
    const ft_dep = b.dependency("freetype", .{
        .target = target,
        .optimize = optimize,
        .@"enable-libpng" = true,
    });
    const ft = ft_dep.artifact("freetype");
    const png_dep = ft_dep.builder.dependency("libpng", .{ .target = target, .optimize = optimize });
    const z_dep = ft_dep.builder.dependency("zlib", .{ .target = target, .optimize = optimize });
    paths.apply(ft);
    paths.apply(png_dep.artifact("png"));
    paths.apply(z_dep.artifact("z"));
    if (target.result.os.tag != .windows) ft.root_module.linkSystemLibrary("m", .{});

    // Share precisely the same FreeType artifact with HarfBuzz, rather than
    // building the different FreeType recipe pinned by HarfBuzz's manifest.
    const hb_dep = b.dependency("harfbuzz", .{
        .target = target,
        .optimize = optimize,
        .@"enable-freetype" = false,
        .@"enable-coretext" = target.result.os.tag == .macos,
    });
    const hb = hb_dep.artifact("harfbuzz");
    paths.apply(hb);
    hb.root_module.linkLibrary(ft);
    inline for (.{ "HAVE_FREETYPE", "HAVE_FT_GET_VAR_BLEND_COORDINATES", "HAVE_FT_SET_VAR_BLEND_COORDINATES", "HAVE_FT_DONE_MM_VAR", "HAVE_FT_GET_TRANSFORM" }) |macro| {
        hb.root_module.addCMacro(macro, "1");
    }
    switch (target.result.os.tag) {
        .windows => {
            hb.root_module.addCMacro("HAVE_UNISCRIBE", "1");
            hb.root_module.addCMacro("HAVE_GDI", "1");
            hb.root_module.linkSystemLibrary("usp10", .{});
            hb.root_module.linkSystemLibrary("gdi32", .{});
            hb.root_module.linkSystemLibrary("rpcrt4", .{});
        },
        .macos => {
            hb.root_module.linkFramework("CoreGraphics", .{});
            hb.root_module.linkFramework("CoreFoundation", .{});
        },
        .linux => hb.root_module.linkSystemLibrary("pthread", .{}),
        else => unreachable,
    }

    const vg_source = b.dependency("plutovg", .{});
    const vg = library(b, "plutovg", target, optimize);
    paths.apply(vg);
    vg.root_module.addIncludePath(vg_source.path("include"));
    vg.root_module.addIncludePath(vg_source.path("source"));
    vg.root_module.addCMacro("PLUTOVG_BUILD", "1");
    vg.root_module.addCMacro("PLUTOVG_BUILD_STATIC", "1");
    vg.root_module.addCSourceFiles(.{
        .root = vg_source.path("source"),
        .files = &.{
            "plutovg-blend.c",     "plutovg-canvas.c",     "plutovg-font.c",
            "plutovg-matrix.c",    "plutovg-paint.c",      "plutovg-path.c",
            "plutovg-rasterize.c", "plutovg-surface.c",    "plutovg-ft-math.c",
            "plutovg-ft-raster.c", "plutovg-ft-stroker.c",
        },
        .flags = &.{ "-std=c11", "-fvisibility=hidden" },
    });
    if (target.result.os.tag != .windows) vg.root_module.linkSystemLibrary("m", .{});
    if (target.result.os.tag == .linux) {
        vg.root_module.addCMacro("HAVE_THREADS_H", "1");
        vg.root_module.linkSystemLibrary("pthread", .{});
    }
    vg.installHeader(vg_source.path("include/plutovg.h"), "plutovg.h");
    b.installArtifact(vg);

    const svg_source = b.dependency("plutosvg", .{});
    const svg = library(b, "plutosvg", target, optimize);
    paths.apply(svg);
    svg.root_module.addIncludePath(svg_source.path("source"));
    svg.root_module.addCMacro("PLUTOSVG_BUILD", "1");
    svg.root_module.addCMacro("PLUTOSVG_BUILD_STATIC", "1");
    svg.root_module.addCMacro("PLUTOVG_BUILD_STATIC", "1");
    svg.root_module.addCMacro("PLUTOSVG_HAS_FREETYPE", "1");
    svg.root_module.addCSourceFile(.{
        .file = svg_source.path("source/plutosvg.c"),
        .flags = &.{ "-std=c99", "-fvisibility=hidden" },
    });
    svg.root_module.linkLibrary(vg);
    svg.root_module.linkLibrary(ft);
    if (target.result.os.tag != .windows) svg.root_module.linkSystemLibrary("m", .{});
    svg.installHeader(svg_source.path("source/plutosvg.h"), "plutosvg.h");
    svg.installHeader(svg_source.path("source/plutosvg-ft.h"), "plutosvg-ft.h");
    svg.installHeader(vg_source.path("include/plutovg.h"), "plutovg.h");
    b.installArtifact(svg);

    const ttf_source = b.dependency("sdl_ttf", .{});
    const ttf = library(b, "SDL3_ttf", target, optimize);
    paths.apply(ttf);
    ttf.root_module.addIncludePath(ttf_source.path("include"));
    ttf.root_module.addIncludePath(ttf_source.path("src"));
    ttf.root_module.addCMacro("BUILD_SDL", "1");
    ttf.root_module.addCMacro("TTF_USE_HARFBUZZ", "1");
    ttf.root_module.addCMacro("TTF_USE_PLUTOSVG", "1");
    ttf.root_module.addCMacro("PLUTOSVG_BUILD_STATIC", "1");
    ttf.root_module.addCMacro("PLUTOVG_BUILD_STATIC", "1");
    ttf.root_module.addCMacro("SDL_BUILD_MAJOR_VERSION", "3");
    ttf.root_module.addCMacro("SDL_BUILD_MINOR_VERSION", "2");
    ttf.root_module.addCMacro("SDL_BUILD_MICRO_VERSION", "2");
    ttf.root_module.linkLibrary(sdl);
    ttf.root_module.linkLibrary(ft);
    ttf.root_module.linkLibrary(hb);
    ttf.root_module.linkLibrary(svg);
    const ttf_flags: []const []const u8 = &.{ "-std=c99", "-fvisibility=hidden" };
    ttf.root_module.addCSourceFiles(.{
        .root = ttf_source.path("src"),
        .files = &.{ "SDL_gpu_textengine.c", "SDL_hashtable.c", "SDL_hashtable_ttf.c", "SDL_renderer_textengine.c", "SDL_surface_textengine.c" },
        .flags = ttf_flags,
    });
    // SDL_ttf.c gets two upstream fixes not yet in a release (see the patch).
    ttf.root_module.addCSourceFile(.{
        .file = patchSource(b, ttf_source.path("src/SDL_ttf.c"), b.path("patches/sdl_ttf-3.2.2.txt"), "SDL_ttf.c"),
        .flags = ttf_flags,
    });
    ttf.installHeadersDirectory(ttf_source.path("include/SDL3_ttf"), "SDL3_ttf", .{});
    b.installArtifact(ttf);

    b.addNamedLazyPath("license-sdl", sdl_source.path("LICENSE.txt"));
    b.addNamedLazyPath("license-sdl-ttf", ttf_source.path("LICENSE.txt"));
    b.addNamedLazyPath("license-plutosvg", svg_source.path("LICENSE"));
    b.addNamedLazyPath("license-plutovg", vg_source.path("LICENSE"));
    b.addNamedLazyPath("license-sdl-build", b.path("LICENSE-SDL-build"));
    const ft_source = ft_dep.builder.dependency("freetype", .{});
    b.addNamedLazyPath("license-freetype", ft_source.path("docs/FTL.TXT"));
    b.addNamedLazyPath("license-freetype-gpl", ft_source.path("docs/GPLv2.TXT"));
    b.addNamedLazyPath("license-freetype-notice", ft_source.path("LICENSE.TXT"));
    b.addNamedLazyPath("license-harfbuzz", hb_dep.builder.dependency("harfbuzz", .{}).path("COPYING"));
    b.addNamedLazyPath("license-libpng", png_dep.builder.dependency("libpng", .{}).path("LICENSE"));
    b.addNamedLazyPath("license-zlib", z_dep.builder.dependency("zlib", .{}).path("LICENSE"));
    b.addNamedLazyPath("license-freetype-build", ft_dep.path("LICENSE"));
    b.addNamedLazyPath("license-harfbuzz-build", hb_dep.path("LICENSE"));
    b.addNamedLazyPath("license-libpng-build", png_dep.path("LICENSE"));
    b.addNamedLazyPath("license-zlib-build", z_dep.path("LICENSE"));
}

fn library(b: *std.Build, name: []const u8, target: std.Build.ResolvedTarget, optimize: std.builtin.OptimizeMode) *std.Build.Step.Compile {
    return b.addLibrary(.{
        .name = name,
        .linkage = .static,
        .root_module = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true }),
    });
}

fn systemPaths(b: *std.Build, target: std.Build.ResolvedTarget) SystemPaths {
    var sdk = b.option([]const u8, "macos-sdk", "macOS SDK root (automatically discovered with xcrun on macOS)");
    if (sdk == null and target.result.os.tag == .macos and @import("builtin").os.tag == .macos) {
        sdk = std.mem.trim(u8, b.run(&.{ "xcrun", "--sdk", "macosx", "--show-sdk-path" }), " \t\r\n");
    }
    const include = b.option([]const u8, "system-include-path", "Additional target SDK include directory");
    const library_path = b.option([]const u8, "system-library-path", "Additional target SDK library directory");
    const framework = b.option([]const u8, "system-framework-path", "Additional target SDK framework directory");
    return .{
        .include = if (include) |p| .{ .cwd_relative = p } else if (sdk) |p| .{ .cwd_relative = b.pathJoin(&.{ p, "usr/include" }) } else null,
        .library = if (library_path) |p| .{ .cwd_relative = p } else if (sdk) |p| .{ .cwd_relative = b.pathJoin(&.{ p, "usr/lib" }) } else null,
        .framework = if (framework) |p| .{ .cwd_relative = p } else if (sdk) |p| .{ .cwd_relative = b.pathJoin(&.{ p, "System/Library/Frameworks" }) } else null,
    };
}

// The pinned SDL recipe supplies cached Linux system headers and Wayland protocol
// code. Its own SDL artifact/translated Zig headers are never linked or installed.
// Platform recipes here compile only the explicitly pinned SDL 3.4.20 source.
pub fn recipePath(b: *std.Build, sub_path: []const u8) std.Build.LazyPath {
    return b.dependency("sdl_recipe", .{ .default_target_config = false }).path(sub_path);
}

pub fn lazyDependency(step: *std.Build.Step, name: []const u8, args: anytype) ?*std.Build.Dependency {
    if (step.owner.systemIntegrationOption(name, .{})) return null;
    return step.owner.lazyDependency(name, args);
}

pub fn addDepIncludePath(lib: *std.Build.Step.Compile, name: []const u8, sub_path: []const u8, args: anytype) void {
    if (lazyDependency(&lib.step, name, args)) |dep| lib.root_module.addIncludePath(dep.path(sub_path));
}

pub fn installLicenses(parent: *std.Build, dep: *std.Build.Dependency) void {
    inline for (.{
        .{ "license-sdl", "SDL3.txt" },
        .{ "license-sdl-ttf", "SDL3_ttf.txt" },
        .{ "license-plutosvg", "plutosvg.txt" },
        .{ "license-plutovg", "plutovg.txt" },
        .{ "license-freetype", "freetype-FTL.txt" },
        .{ "license-freetype-gpl", "freetype-GPLv2.txt" },
        .{ "license-freetype-notice", "freetype.txt" },
        .{ "license-harfbuzz", "harfbuzz.txt" },
        .{ "license-libpng", "libpng.txt" },
        .{ "license-zlib", "zlib.txt" },
        .{ "license-sdl-build", "SDL-Zig-build.txt" },
        .{ "license-freetype-build", "freetype-Zig-build.txt" },
        .{ "license-harfbuzz-build", "harfbuzz-Zig-build.txt" },
        .{ "license-libpng-build", "libpng-Zig-build.txt" },
        .{ "license-zlib-build", "zlib-Zig-build.txt" },
    }) |license| {
        parent.getInstallStep().dependOn(&parent.addInstallFile(dep.namedLazyPath(license[0]), "licenses/" ++ license[1]).step);
    }
}

/// Copies a vendored source file with a patch from patches/ applied; the
/// build fails if any block of the patch no longer matches exactly once.
fn patchSource(b: *std.Build, source: std.Build.LazyPath, patch: std.Build.LazyPath, name: []const u8) std.Build.LazyPath {
    const tool = b.addExecutable(.{ .name = "patch-source", .root_module = b.createModule(.{
        .root_source_file = b.path("src/patch-source.zig"),
        .target = b.graph.host,
        .optimize = .fast,
    }) });
    const run = b.addRunArtifact(tool);
    run.addFileArg(source);
    run.addFileArg(patch);
    return run.addOutputFileArg(name);
}