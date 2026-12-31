.PHONY: main install clean
main: build/pzc_internal

install: main
	cp pzcc.sh ~/.local/bin/pzcc
	sed -i "s/^transpiler_code='REPLACE ME'/transpiler_code='REPLACED'/" ~/.local/bin/pzcc
	chmod +x ~/.local/bin/pzcc

	cp build/pzc_internal ~/.local/bin/pzc_internal
	chmod +x ~/.local/bin/pzc_internal

	echo "pzCC installed to ~/.local/bin/pzcc, with auxiliary file ~/.local/bin/pzc_internal"

clean:
	rm -rf *.pzc.c *.preh.h a.out a.out \
	examples/*.pzc.c examples/*.preh.h examples/a.out \
	build/ 


build/pzc_internal: prec_main.c build/prec.tab.c build/prec.tab.h build/lex.yy.c helpers/*.c helpers/*.h
	mkdir -p build/
	$(CC) -g -Wall -Wenum-conversion -Wswitch-enum -L. prec_main.c helpers/*.c build/lex.yy.c build/prec.tab.c -lfl -o build/pzc_internal

build/prec.tab.c build/prec.tab.h: prec.y
	mkdir -p build/
	bison -d -v -o build/prec.tab.c prec.y
build/lex.yy.c: prec.l
	mkdir -p build/
	flex -o build/lex.yy.c prec.l
