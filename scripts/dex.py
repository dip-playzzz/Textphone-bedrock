import os, subprocess
from pathlib import Path

sdk = Path(os.environ["ANDROID_HOME"])
newest = lambda folder: max((sdk / folder).iterdir(), key=lambda p: [int(n) for n in p.name.split("-")[-1].split(".") if n.isdigit()])
jar = newest("platforms") / "android.jar"
out = Path("build/java")
out.mkdir(parents=True, exist_ok=True)
subprocess.run(["javac", "--release", "11", "-classpath", jar, "-d", out, "java/Phone.java"], check=True)
subprocess.run([newest("build-tools") / "d8", "--min-api", "26", "--lib", jar, "--output", out, *out.rglob("*.class")], check=True)
data = (out / "classes.dex").read_bytes()
Path("src/Dex.hpp").write_text("static const unsigned char kDex[] = {%s};\n" % ",".join(map(str, data)))
