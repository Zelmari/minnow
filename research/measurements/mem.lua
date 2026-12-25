local M={}
function M.mem(l) collectgarbage() local t={} for line in io.lines("/proc/self/smaps_rollup") do local k,v=line:match("^(%S+):%s+(%d+) kB") if k then t[k]=tonumber(v)/1024 end end
 io.write(string.format("%-46s RSS %7.1f  PSS %7.1f  USS %7.1f  PrivDirty %6.1f MiB\n",l,t.Rss,t.Pss,t.Private_Clean+t.Private_Dirty,t.Private_Dirty)) end
function M.threads() local n=0 local p=io.popen("ls /proc/"..M.pid().."/task | wc -l") local r=p:read("*n") p:close() return r end
function M.pid() local f=io.open("/proc/self/stat") local r=f:read("*n") f:close() return r end
function M.maps(pat) for line in io.lines("/proc/self/maps") do local s=line:match("(/%S*"..pat.."%S*)") if s then return s end end return "not mapped" end
return M
