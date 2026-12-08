const std = @import("std");

pub fn main(init: std.process.Init) !void {
    const args = try init.minimal.args.toSlice(init.arena.allocator());
    if (args.len != 5) return error.InvalidArguments;
    const io = init.io;
    const cwd = std.Io.Dir.cwd();
    const file = try cwd.openFile(io, args[1], .{});
    defer file.close(io);
    var buffer: [16 * 1024]u8 = undefined;
    var reader = file.reader(io, &buffer);
    var hash = std.crypto.hash.sha2.Sha256.init(.{});
    var chunk: [16 * 1024]u8 = undefined;
    while (true) {
        const n = try reader.interface.readSliceShort(&chunk);
        if (n == 0) break;
        hash.update(chunk[0..n]);
    }
    const digest = hash.finalResult();
    var expected: [32]u8 = undefined;
    _ = try std.fmt.hexToBytes(&expected, args[2]);
    if (!std.mem.eql(u8, &digest, &expected)) return error.ArchiveChecksumMismatch;
    try reader.seekTo(0);
    try cwd.createDirPath(io, args[4]);
    const dest = try cwd.openDir(io, args[4], .{});
    defer dest.close(io);
    if (std.mem.eql(u8, args[3], "zip")) {
        try std.zip.extract(dest, &reader, .{});
    } else if (std.mem.eql(u8, args[3], "tar_gz")) {
        var window: [std.compress.flate.max_window_len]u8 = undefined;
        var gzip = std.compress.flate.Decompress.init(&reader.interface, .gzip, &window);
        try std.tar.extract(io, dest, &gzip.reader, .{});
    } else return error.InvalidArchiveFormat;
}
