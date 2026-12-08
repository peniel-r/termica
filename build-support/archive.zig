const std = @import("std");

pub const Format = enum { zip, tar_gz };

pub fn fetch(b: *std.Build, url: []const u8, sha256: []const u8, format: Format, name: []const u8) std.Build.LazyPath {
    const download = b.addSystemCommand(&.{ "curl", "--location", "--fail", "--silent", "--show-error", url, "--output" });
    const input = download.addOutputFileArg(if (format == .zip) "archive.zip" else "archive.tar.gz");
    const tool = b.addExecutable(.{ .name = "extract-archive", .root_module = b.createModule(.{
        .root_source_file = b.path("build-support/extract-archive.zig"),
        .target = b.graph.host,
        .optimize = .fast,
    }) });
    const extract = b.addRunArtifact(tool);
    extract.addFileArg(input);
    extract.addArgs(&.{ sha256, @tagName(format) });
    return extract.addOutputDirectoryArg(name);
}
