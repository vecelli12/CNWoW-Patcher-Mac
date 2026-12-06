.PHONY: all app probe test zip clean

all: app

app:
	chmod +x scripts/build_app.sh
	./scripts/build_app.sh

probe:
	mkdir -p build
	clang -arch arm64 -mmacosx-version-min=14.0 -O2 -Wall -Wextra -Werror core/mach_patcher.c cli/cnwow_probe.c -o build/cnwow-probe
	codesign --force --sign - build/cnwow-probe

test:
	chmod +x tests/run_tests.sh
	./tests/run_tests.sh

zip: app
	ditto -c -k --sequesterRsrc --keepParent "build/CN-WoW Patcher.app" "build/CN-WoW-Patcher-Mac-arm64.zip"

clean:
	rm -rf build
