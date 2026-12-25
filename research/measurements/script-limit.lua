-- can a count hook stop a runaway loop, and what does the hook cost?
local clock=os.clock
local function work() local t=0 for i=1,3e7 do t=t+(i%7) end return t end
local t0=clock(); work(); local base=clock()-t0
debug.sethook(function() end,"",10000); t0=clock(); work(); local hooked=clock()-t0; debug.sethook()
local start=clock()
debug.sethook(function() if clock()-start>0.05 then error("script ran too long",0) end end,"",10000)
local limit=clock()+2
local ok,err=pcall(function() local x=0 while true do x=x+1 if x%1e8==0 and clock()>limit then error("NOT STOPPED by hook",0) end end end)
debug.sethook()
print(_VERSION, jit and jit.version or "", ("hook cost %+.1f%%"):format((hooked/base-1)*100), ("runaway: %s after %.0f ms"):format(err,(clock()-start)*1000))
