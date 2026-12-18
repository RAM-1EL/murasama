#!/bin/sh
# dxc-bin's Linux DXC with its own libraries: one program path for tools that take --dxc <file>
D=$(cd "$(dirname "$0")/../../app/thirdparty/reblue-XenosRecomp/thirdparty/dxc-bin" && pwd)
LD_LIBRARY_PATH="$D/lib/x64${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" exec "$D/bin/x64/dxc-linux" "$@"
