param(
    [string]$Root = 'D:\csgvm',
    [string]$Jdk = ''
)
$ErrorActionPreference = 'Continue'
$csgc = Join-Path $Root 'build\csgc.exe'
$pruned = Join-Path $Root 'build\deps\jdk17-used'
$deps = Join-Path $Root 'build\deps'
$work = Join-Path $Root 'build\p0-smoke'
if (-not (Test-Path $csgc)) { throw "missing $csgc (run make first)" }
if (-not (Test-Path $pruned)) { throw "missing pruned JDK view; run scripts/p0-jdk-scan.py first" }
$coreJar = Join-Path $deps 'jars\spring-core-6.0.14.jar'
$jclJar = Join-Path $deps 'jars\spring-jcl-6.0.14.jar'
if (-not (Test-Path $coreJar)) { throw "missing cached spring-core jar; run scripts/p0-deps.ps1 first" }
if (-not $Jdk) { $Jdk = $env:CSG_JDK17; if (-not $Jdk) { $Jdk = $env:JAVA_HOME } }

if (Test-Path $work) { Remove-Item -Recurse -Force $work }
New-Item -ItemType Directory -Path "$work\src","$work\classes" -Force | Out-Null
$utf8 = New-Object System.Text.UTF8Encoding($false)
$fail = 0

function Check([string]$name, [string]$want, [string]$got) {
    if ($got -eq $want) { Write-Output "PASS $name ($got)" }
    else { Write-Output "FAIL ${name}: want [$want] got [$got]"; $script:fail++ }
}

# --- 1) JDK17-only class through pruned platform view ---
[IO.File]::WriteAllText("$work\src\P0JdkProbe.java", @'
import java.util.List;
public class P0JdkProbe {
    public static int f() { StringBuilder sb = new StringBuilder(); sb.append("ab"); return sb.length(); }
    public static Object keep(List l) { return l; }
    public static void main(String[] a) { System.out.println(f()); }
}
'@, $utf8)
& $csgc --platform $pruned "$work\src\P0JdkProbe.java" -d "$work\classes"
Check 'jdk-pruned-compile' '0' "$LASTEXITCODE"
$out = (& java -cp "$work\classes" P0JdkProbe 2>&1) -join "`n"
Check 'jdk-pruned-run' '2' $out.Trim()

# --- 2) JDK17 jmod platform mode (optional if JDK path provided) ---
if ($Jdk) {
    $jmods = Join-Path $Jdk 'jmods'
    if (Test-Path $jmods) {
        & $csgc --platform $jmods "$work\src\P0JdkProbe.java" -d "$work\classes-jmod"
        Check 'jdk-jmods-compile' '0' "$LASTEXITCODE"
        $out = (& java -cp "$work\classes-jmod" P0JdkProbe 2>&1) -join "`n"
        Check 'jdk-jmods-run' '2' $out.Trim()
    }
}

# --- 3) Spring Core jar dependency via -cp ---
[IO.File]::WriteAllText("$work\src\P0JarProbe.java", @'
import org.springframework.util.StopWatch;
public class P0JarProbe {
    public static boolean f() { StopWatch sw = new StopWatch(); sw.start(); sw.stop(); return sw.getTotalTimeMillis() >= 0; }
    public static void main(String[] a) { System.out.println(f()); }
}
'@, $utf8)
$cp = "$coreJar;$jclJar"
& $csgc --platform $pruned -cp $cp "$work\src\P0JarProbe.java" -d "$work\classes"
Check 'jar-compile' '0' "$LASTEXITCODE"
$out = (& java -cp "$work\classes;$cp" P0JarProbe 2>&1) -join "`n"
Check 'jar-run' 'true' $out.Trim()

# --- 4) Module batch compile: cross-package cyclic refs, package dirs, -parameters ---
New-Item -ItemType Directory -Path "$work\mod\a","$work\mod\b","$work\modout" -Force | Out-Null
[IO.File]::WriteAllText("$work\mod\a\A.java", @'
package a;
import b.B;
public class A {
    public int g() { return 20; }
    public int f(B b) { return b.g() + 1; }
    public static void main(String[] x) { System.out.println(new A().f(new B())); }
}
'@, $utf8)
[IO.File]::WriteAllText("$work\mod\b\B.java", @'
package b;
import a.A;
public class B {
    public int g() { return 20; }
    public int h(A a) { return a.g(); }
}
'@, $utf8)
& $csgc --platform $pruned --module "$work\mod" -d "$work\modout" --parameters
Check 'module-compile' '0' "$LASTEXITCODE"
Check 'module-layout-A' 'True' "$(Test-Path "$work\modout\a\A.class")"
Check 'module-layout-B' 'True' "$(Test-Path "$work\modout\b\B.class")"
$out = (& java -cp "$work\modout" a.A 2>&1) -join "`n"
Check 'module-run' '21' $out.Trim()
$javap = if ($Jdk) { Join-Path $Jdk 'bin\javap.exe' } else { 'javap' }
$jv = (& $javap -v "$work\modout\a\A.class" 2>&1) -join "`n"
Check 'module-parameters-attr' 'True' "$($jv -match 'MethodParameters')"

if ($fail -gt 0) { Write-Output "P0 smoke FAILED: $fail"; exit 1 }
Write-Output 'P0 smoke PASSED'
exit 0