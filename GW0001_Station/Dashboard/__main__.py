import os,sys
if sys.stdout is None:sys.stdout=open(os.devnull,'w')
if sys.stderr is None:sys.stderr=sys.stdout
try:
    from station import main
    if '--check' in sys.argv:print('Station runtime OK')
    else:main()
except Exception as exc:
    if sys.platform=='win32':
        import ctypes
        ctypes.windll.user32.MessageBoxW(None,str(exc)+'\nPython 3.10+ with Tcl/Tk required.','GW001 Station',16)
    raise
