test: dupltest.exe

dupltest.exe: dupltest.c
	i686-w64-mingw32-gcc -O2 -g -o $@ $< -ld3d11 -ldxgi -luuid

clean:
	rm -f dupltest.exe *.bmp
