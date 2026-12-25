import subprocess,signal,time
p=subprocess.Popen(["lua","-e","while true do end"],stderr=subprocess.PIPE,preexec_fn=lambda: signal.signal(signal.SIGINT,signal.default_int_handler))
time.sleep(0.2); t=time.time(); p.send_signal(signal.SIGINT)
try: err=p.communicate(timeout=3)[1].decode().splitlines()[0]; print("on-demand hook: stopped %.2f ms after the signal:"%((time.time()-t)*1000),err)
except subprocess.TimeoutExpired: p.kill(); print("NOT stopped")
