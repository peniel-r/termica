//! Applies a text patch to one vendored source file at build time.
//!
//!     patch-source INPUT PATCH OUTPUT
//!
//! PATCH holds blocks of
//!
//!     @@ find
//!     <exact text>
//!     @@ replace
//!     <new text>
//!     @@ end
//!
//! Lines before the first block, and between blocks, are comments. Each
//! find text must occur exactly once in the file as it stands when its block
//! is applied, so a dependency bump that moves or fixes the code fails the
//! build instead of silently skipping the patch.
const std = @import("std");

pub fn main(init: std.process.Init) !void {
    const gpa = init.arena.allocator();
    const args = try init.minimal.args.toSlice(gpa);
    if (args.len != 4) return error.InvalidArguments;
    const io = init.io;
    const cwd = std.Io.Dir.cwd();

    var text = try cwd.readFileAlloc(io, args[1], gpa, .limited(64 * 1024 * 1024));
    const patch = try cwd.readFileAlloc(io, args[2], gpa, .limited(1024 * 1024));

    var blocks: usize = 0;
    var rest: []const u8 = patch;
    while (std.mem.indexOf(u8, rest, "@@ find\n")) |start| {
        rest = rest[start + "@@ find\n".len ..];
        const mid = std.mem.indexOf(u8, rest, "@@ replace\n") orelse return error.PatchMissingReplace;
        const find = rest[0..mid];
        rest = rest[mid + "@@ replace\n".len ..];
        const end = std.mem.indexOf(u8, rest, "@@ end\n") orelse return error.PatchMissingEnd;
        const replace = rest[0..end];
        rest = rest[end + "@@ end\n".len ..];
        blocks += 1;

        const at = std.mem.indexOf(u8, text, find) orelse {
            std.log.err("{s}: block {d} not found in {s}", .{ args[2], blocks, args[1] });
            return error.PatchDoesNotApply;
        };
        if (std.mem.indexOf(u8, text[at + 1 ..], find) != null) {
            std.log.err("{s}: block {d} matches more than once in {s}", .{ args[2], blocks, args[1] });
            return error.PatchDoesNotApply;
        }
        text = try std.mem.concat(gpa, u8, &.{ text[0..at], replace, text[at + find.len ..] });
    }
    if (blocks == 0) return error.PatchIsEmpty;
    try cwd.writeFile(io, .{ .sub_path = args[3], .data = text });
}
