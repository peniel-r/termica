const std = @import("std");

pub fn link(b: *std.Build, exe: *std.Build.Step.Compile, target: std.Build.ResolvedTarget, runtime_path: ?[]const u8, runtime_dll: ?[]const u8) !void {
    switch (target.result.os.tag) {
        .windows => {
            if (target.result.cpu.arch != .x86_64) return error.AddressSanitizerRequiresWindowsX64;
            const path = runtime_path orelse switch (b.runFallible(&.{ "x86_64-w64-mingw32-clang", "--print-runtime-dir" }, .{ .stderr_behavior = .ignore })) {
                .success => |out| std.mem.trim(u8, out, &std.ascii.whitespace),
                else => {
                    std.log.err("AddressSanitizer needs the LLVM-MinGW runtime: provide -Dasan-runtime-path=<lib/clang/VERSION/lib/windows> and optionally -Dasan-dll=<DLL>", .{});
                    return error.AddressSanitizerRuntimeRequired;
                },
            };
            exe.root_module.addObjectFile(.{ .cwd_relative = b.pathJoin(&.{ path, "libclang_rt.asan_dynamic-x86_64.dll.a" }) });
            exe.root_module.addObjectFile(.{ .cwd_relative = b.pathJoin(&.{ path, "libclang_rt.asan_dynamic_runtime_thunk-x86_64.a" }) });
            const dll = runtime_dll orelse b.pathJoin(&.{ path, "../../../../../bin/libclang_rt.asan_dynamic-x86_64.dll" });
            b.getInstallStep().dependOn(&b.addInstallBinFile(.{ .cwd_relative = dll }, "libclang_rt.asan_dynamic-x86_64.dll").step);
        },
        .linux => {
            if (runtime_path) |path| exe.root_module.addLibraryPath(.{ .cwd_relative = path });
            exe.root_module.linkSystemLibrary("asan", .{ .use_pkg_config = .no, .needed = true });
        },
        .macos => {
            const path = runtime_path orelse b.pathJoin(&.{ std.mem.trim(u8, b.run(&.{ "clang", "--print-resource-dir" }), &std.ascii.whitespace), "lib/darwin" });
            exe.root_module.addLibraryPath(.{ .cwd_relative = path });
            exe.root_module.addRPath(.{ .cwd_relative = path });
            exe.root_module.linkSystemLibrary("clang_rt.asan_osx_dynamic", .{ .use_pkg_config = .no, .needed = true });
        },
        else => unreachable,
    }
}
