// Zig 0.17.1 compatibility candidate; not yet compiled.
const std=@import("std");
const qs=[_] []const u8{"rhdf","iyu","zpl","mcya","oeac","a","x","hello","!","m","q","bc"};
const Owned=[6][]u8;
const Span=extern struct{off:u32,len:u32};
const Flat=[6]Span;
comptime { if (@sizeOf(Flat)!=48) @compileError("flat row layout mismatch"); }
fn byte(i:usize,f:usize,j:usize) u8{return 'a'+@as(u8,@intCast((i*17+f*11+j*13+j*j*3+i/7)%26));}
fn length(i:usize,f:usize) usize{return 1+(i*13+f*17)%48;}
fn contains(s:[]const u8,q:[]const u8) bool{
 if(q.len>s.len)return false;
 for(0..s.len-q.len+1)|x|{var y:usize=0;while(y<q.len and s[x+y]==q[y]):(y+=1){}if(y==q.len)return true;}return false;
}
const Result=struct{hits:u64=0,hash:u64=14695981039346656037};
fn scan(comptime is_flat:bool,n:usize,rounds:usize,rows:[]const Owned,flat:[]const Flat,pool:[]const u8) Result{
 var r=Result{};
 for(0..rounds)|_|{for(qs)|q|{for(0..n)|i|{var s:usize=0;
 for(0..6)|f|{const bytes:[]const u8=if(is_flat) pool[@as(usize,flat[i][f].off)..@as(usize,flat[i][f].off)+@as(usize,flat[i][f].len)] else rows[i][f];if(contains(bytes,q))s+=6-f;}
 if(s!=0){r.hits+=1;r.hash=(r.hash *% 1099511628211)^@as(u64,@intCast((i+1)*131+s));}
 }}}return r;
}
fn nowNs(io:std.Io) !u64 {
 const ns=std.Io.Timestamp.now(io,.awake).nanoseconds;
 if(ns<0 or ns>@as(i96,0xffffffffffffffff))return error.ClockOutOfRange;
 return @intCast(ns);
}
fn elapsedNs(io:std.Io,begin:u64) !u64 {
 const end=try nowNs(io);
 if(end<begin)return error.ClockWentBackwards;
 return end-begin;
}
pub fn main(init:std.process.Init) !void{
 const a=std.heap.c_allocator; // link -lc, use system allocator rather than debug allocator
 const args=try init.minimal.args.toSlice(init.arena.allocator());if(args.len!=4)return error.InvalidArguments;
 const is_flat=std.mem.eql(u8,args[1],"flat");if(!is_flat and !std.mem.eql(u8,args[1],"aos"))return error.InvalidArguments;
 const n=try std.fmt.parseInt(usize,args[2],10);const rounds=try std.fmt.parseInt(usize,args[3],10);if((n!=100 and n!=1000 and n!=10000) or rounds<1 or rounds>64)return error.InvalidArguments;
 var payload:usize=0;for(0..n)|i|{for(0..6)|f|{payload+=length(i,f);}}
 const begin=try nowNs(init.io);const rows=try a.alloc(Owned,if(is_flat) 0 else n);defer a.free(rows);
 const flat=try a.alloc(Flat,if(is_flat) n else 0);defer a.free(flat);
 const pool=try a.alloc(u8,if(is_flat) payload else 0);defer a.free(pool);
 var initialized:usize=0;defer {for(rows[0..initialized])|r|{for(r)|s|a.free(s);}}
 if(is_flat){var at:usize=0;for(0..n)|i|{for(0..6)|f|{const l=length(i,f);flat[i][f]=.{.off=@intCast(at),.len=@intCast(l)};for(0..l)|j|{pool[at]=byte(i,f,j);at+=1;}}}}
 else{for(0..n)|i|{var cnt:usize=0;errdefer {for(rows[i][0..cnt])|s|a.free(s);}for(0..6)|f|{const l=length(i,f);const s=try a.alloc(u8,l);rows[i][f]=s;cnt+=1;for(0..l)|j|s[j]=byte(i,f,j);}initialized+=1;}}
 const built=try elapsedNs(init.io,begin);const warm=if(is_flat) scan(true,n,1,rows,flat,pool) else scan(false,n,1,rows,flat,pool);const start=try nowNs(init.io);
 const res=if(is_flat) scan(true,n,rounds,rows,flat,pool) else scan(false,n,rounds,rows,flat,pool);const elapsed=try elapsedNs(init.io,start);if(elapsed==0)return error.ClockResolutionTooCoarse;
 std.debug.print("zig,{s},{d},{d},{d},{d},{d},{d},{d},{d},{d},{d}\n",.{args[1],n,rounds,warm.hits,warm.hash,res.hits,res.hash,built,elapsed,if(is_flat) @as(usize,@sizeOf(Flat)) else @as(usize,@sizeOf(Owned)),payload});
}
