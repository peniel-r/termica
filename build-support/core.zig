const std = @import("std");

pub fn link(b: *std.Build, exe: *std.Build.Step.Compile, target: std.Build.ResolvedTarget, optimize: std.builtin.Optimize) void {
    const toml = b.dependency("tomlc17", .{});
    const toml_lib = library(b, "tomlc17", target, optimize);
    const sanitize = exe.root_module.sanitize_c == .full;
    toml_lib.root_module.sanitize_c = exe.root_module.sanitize_c;
    toml_lib.root_module.addCSourceFile(.{ .file = toml.path("src/tomlc17.c"), .flags = if (sanitize)
        &.{ "-std=c17", "-fsanitize=address", "-fno-omit-frame-pointer", "-g" }
    else
        &.{"-std=c17"} });
    toml_lib.installHeadersDirectory(toml.path("src"), "", .{ .include_extensions = &.{".h"} });
    exe.root_module.linkLibrary(toml_lib);

    const lua = b.dependency("lua", .{});
    const lua_lib = library(b, "lua", target, optimize);
    lua_lib.root_module.sanitize_c = exe.root_module.sanitize_c;
    lua_lib.root_module.addCSourceFiles(.{ .root = lua.path(""), .files = &.{
        "lapi.c", "lcode.c", "lctype.c", "ldebug.c", "ldo.c", "ldump.c", "lfunc.c",
        "lgc.c", "llex.c", "lmem.c", "lobject.c", "lopcodes.c", "lparser.c", "lstate.c",
        "lstring.c", "ltable.c", "ltm.c", "lundump.c", "lvm.c", "lzio.c", "lauxlib.c",
        "lbaselib.c", "lcorolib.c", "ldblib.c", "liolib.c", "lmathlib.c", "loadlib.c",
        "loslib.c", "lstrlib.c", "ltablib.c", "lutf8lib.c", "linit.c",
    }, .flags = if (sanitize)
        &.{ "-std=c99", "-fsanitize=address", "-fno-omit-frame-pointer", "-g" }
    else
        &.{"-std=c99"} });
    lua_lib.installHeadersDirectory(lua.path(""), "", .{ .include_extensions = &.{".h"} });
    switch (target.result.os.tag) {
        .linux => {
            lua_lib.root_module.addCMacro("LUA_USE_LINUX", "1");
            lua_lib.root_module.linkSystemLibrary("dl", .{});
        },
        .macos => lua_lib.root_module.addCMacro("LUA_USE_MACOSX", "1"),
        else => {},
    }
    exe.root_module.linkLibrary(lua_lib);

    // PCRE2 10.46 ships a build.zig for an older Zig API. Use its verified
    // release archive as source data without executing that build script.
    const pin = @import("../build.zig.zon").archives.pcre2;
    const pcre = @import("archive.zig").fetch(b, pin.url, pin.sha256, .tar_gz, "pcre2").path(b, "pcre2-10.46");
    const pcre_lib = library(b, "pcre2-8", target, optimize);
    const generated = b.addWriteFiles();
    _ = generated.addCopyFile(pcre.path(b, "src/config.h.generic"), "config.h");
    const header = generated.addCopyFile(pcre.path(b, "src/pcre2.h.generic"), "pcre2.h");
    const tables = generated.addCopyFile(pcre.path(b, "src/pcre2_chartables.c.dist"), "pcre2_chartables.c");
    pcre_lib.root_module.addIncludePath(generated.getDirectory());
    pcre_lib.root_module.addIncludePath(pcre.path(b, "src"));
    for ([_][]const u8{
        "HAVE_CONFIG_H", "SUPPORT_PCRE2_8", "SUPPORT_UNICODE", "HAVE_MEMMOVE",
        "HAVE_STDLIB_H", "HAVE_STDINT_H", "HAVE_INTTYPES_H", "HAVE_LIMITS_H",
        "HAVE_STRING_H", "HAVE_STRERROR", "PCRE2_STATIC",
    }) |macro| pcre_lib.root_module.addCMacro(macro, "1");
    pcre_lib.root_module.addCMacro("PCRE2_CODE_UNIT_WIDTH", "8");
    pcre_lib.root_module.addCSourceFiles(.{ .root = pcre.path(b, "src"), .files = &.{
        "pcre2_auto_possess.c", "pcre2_chkdint.c", "pcre2_compile.c", "pcre2_compile_class.c",
        "pcre2_config.c", "pcre2_context.c", "pcre2_convert.c", "pcre2_dfa_match.c",
        "pcre2_error.c", "pcre2_extuni.c", "pcre2_find_bracket.c", "pcre2_jit_compile.c",
        "pcre2_maketables.c", "pcre2_match.c", "pcre2_match_data.c", "pcre2_newline.c",
        "pcre2_ord2utf.c", "pcre2_pattern_info.c", "pcre2_script_run.c", "pcre2_serialize.c",
        "pcre2_string_utils.c", "pcre2_study.c", "pcre2_substitute.c", "pcre2_substring.c",
        "pcre2_tables.c", "pcre2_ucd.c", "pcre2_valid_utf.c", "pcre2_xclass.c",
    }, .flags = &.{"-std=c99"} });
    pcre_lib.root_module.addCSourceFile(.{ .file = tables, .flags = &.{"-std=c99"} });
    pcre_lib.installHeader(header, "pcre2.h");
    exe.root_module.addCMacro("PCRE2_STATIC", "1");
    exe.root_module.linkLibrary(pcre_lib);
    if (target.result.os.tag != .windows) exe.root_module.linkSystemLibrary("m", .{});

    const clay = b.dependency("clay", .{});
    const clay_lib = library(b, "clay", target, optimize);
    clay_lib.root_module.sanitize_c = exe.root_module.sanitize_c;
    clay_lib.root_module.addIncludePath(clay.path("clay-0.14"));
    clay_lib.root_module.addCSourceFile(.{
        .file = b.path("src/clay_impl.c"),
        .flags = if (sanitize)
            &.{ "-std=c99", "-fsanitize=address", "-fno-omit-frame-pointer", "-g" }
        else
            &.{"-std=c99"},
    });
    clay_lib.installHeader(clay.path("clay-0.14/clay.h"), "clay.h");
    exe.root_module.linkLibrary(clay_lib);

    b.getInstallStep().dependOn(&b.addInstallFile(toml.path("LICENSE"), "licenses/tomlc17.txt").step);
    b.getInstallStep().dependOn(&b.addInstallFile(clay.path("clay-0.14/LICENSE.md"), "licenses/clay.txt").step);
    b.getInstallStep().dependOn(&b.addInstallFile(pcre.path(b, "LICENCE.md"), "licenses/PCRE2.txt").step);
}

fn library(b: *std.Build, name: []const u8, target: std.Build.ResolvedTarget, optimize: std.builtin.Optimize) *std.Build.Step.Compile {
    return b.addLibrary(.{ .name = name, .linkage = .static, .root_module = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
    }) });
}
