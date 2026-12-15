import pathlib
import subprocess
import sys

optimizer, filecheck = sys.argv[1:]
fixture = pathlib.Path(__file__).with_name("guard.mlir")
text = fixture.read_bytes()
output = subprocess.check_output([optimizer, "--lower-to-llvm"], input=text)
subprocess.run([filecheck, str(fixture)], input=output, check=True)
for old, new, diagnostic in [(b"assertion", b"bogus", b"unknown guard reason"),
                             (b"00112233", b"bad", b"canonical graph node UUID")]:
    p = subprocess.run([optimizer, "--emit-llvm"], input=text.replace(old, new),
                       capture_output=True)
    assert p.returncode == 1 and diagnostic in p.stderr, p
