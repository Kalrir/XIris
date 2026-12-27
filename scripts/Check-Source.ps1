[CmdletBinding()]
param([string]$Root = (Split-Path $PSScriptRoot -Parent))   # the folder that holds src (another one to try the script on old source)
# Refuses two mistakes that reached players before, in the C++ under src. Run by scripts\Test.ps1, so on GitHub too.
#   thread        a thread or std::async started where nothing catches the failure to start it: that ends the game.
#   frame-number  a frame number compared with another plus or minus 1 or 2. Frame numbers count the game's updates, and
#                 with a drawing limit several updates pass between two pictures, so "drawn last frame" is never true.
# A line that is right as it stands says why, at its end:   // allow(frame-number): counted in pictures
# A pattern that turns out wrong twice is taken out.
$ErrorActionPreference = 'Stop'
$say = @{
    'thread' = 'this starts a thread, and nothing here catches it when Windows has none to give: the game or the helper would end. ' +
        'Put the start in try { ... } catch (const std::exception &) { ... } and do the work without a thread there, or leave it out ' +
        '(std::system_error or std::bad_alloc alone is not enough: either can be thrown).'
    'frame-number' = 'this takes "the frame before" as the frame number less 1 or 2. Frame numbers count game updates, and with a drawing ' +
        'limit several pass between two pictures. If it means the last picture, compare with previous_picture_, use drawn_lately() ' +
        '(game_clock.hpp), or count in picture_frame().'
}
# A name as a comparison has it: o->a[i].frame, frame_, picture_frame()
$part = '[A-Za-z_]\w*(?:\[(?:[^\[\]]|\[[^\[\]]*\])*\]|\(\))?'
$value = "\b$part(?:(?:\.|->|::)$part)*"
$near = '\s*[+-]\s*[12]u?\b(?!\.)'
$compare = '\s*(?:==|!=|<=|>=|<(?!<)|(?<![->])>(?!>))\s*'
$frames = [regex]"(?<a>$value)$near$compare(?<b>$value)|(?<a>$value)$compare(?<b>$value)$near"
$starts = [regex]'\bstd::(?:async\s*\(|j?thread(?:\s+\w+)?\s*[({](?!\s*[)}])|make_(?:unique|shared)\s*<\s*std::j?thread\s*>\s*\((?!\s*\)))'
# Comments and texts, blanked before the search with every other character left at its place.
$words = [regex]'R"([^\s()\\]{0,16})\([\s\S]*?\)\1"|//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\\n])*"|(?<![0-9A-Fa-f])''(?:\\.|[^''\\\n])*'''

# Whether a try block round `at` catches whatever a thread's start throws.
function Test-Caught([string]$Code, [int]$At) {
    for ($i = $At - 1; $i -ge 0; --$i) {
        if ($Code[$i] -eq '}') {
            for ($depth = 1; $depth -and $i -gt 0) { --$i; if ($Code[$i] -eq '}') { ++$depth } elseif ($Code[$i] -eq '{') { --$depth } }
        } elseif ($Code[$i] -eq '{' -and $Code.Substring([Math]::Max(0, $i - 40), [Math]::Min(40, $i)) -match '\btry\s*$') {
            $end = $i
            for ($depth = 1; $depth -and $end -lt $Code.Length - 1) { ++$end; if ($Code[$end] -eq '{') { ++$depth } elseif ($Code[$end] -eq '}') { --$depth } }
            $catch = [regex]::new('\G\s*catch\s*\(([^)]*)\)\s*(?<block>\{(?>[^{}]+|\{(?<d>)|\}(?<-d>))*(?(d)(?!))\})')
            for ($m = $catch.Match($Code, $end + 1); $m.Success; $m = $m.NextMatch()) {
                if ($m.Groups[1].Value -match '\.\.\.|\bstd::exception\b') { return $true }
            }
        }
    }
    return $false
}

$bad = 0; $files = 0; $seen = @{ 'thread' = 0; 'frame-number' = 0 }
foreach ($file in Get-ChildItem -LiteralPath (Join-Path $Root 'src') -Recurse -File -Include *.cpp, *.hpp, *.h, *.inl | Sort-Object FullName) {
    ++$files
    $text = [IO.File]::ReadAllText($file.FullName)
    if (-not $starts.IsMatch($text) -and -not $frames.IsMatch($text)) { continue }
    $code = $words.Replace($text, [Text.RegularExpressions.MatchEvaluator] { param($m) $m.Value -replace '[^\r\n]', ' ' })
    $found = @(foreach ($m in $starts.Matches($code)) { @{ Rule = 'thread'; At = $m; Bad = -not (Test-Caught $code $m.Index) } }
        foreach ($m in $frames.Matches($code)) {
            $sides = @($m.Groups['a'].Value, $m.Groups['b'].Value | ForEach-Object { $_ -replace '\[.*?\](?=\.|->|$)' })
            if ($sides -match 'picture_frame\(\)$' -or -not ($sides -match 'frame_?(\(\))?$')) { continue }
            @{ Rule = 'frame-number'; At = $m; Bad = $true }
        })
    $lines = $text -split '\r?\n'
    foreach ($f in $found) {
        $rule = $f.Rule
        ++$seen[$rule]
        if (-not $f.Bad) { continue }
        $first = $text.Substring(0, $f.At.Index).Split("`n").Count
        $last = $first + $f.At.Value.Split("`n").Count - 1
        $why = $null
        if (($lines[($first - 1)..($last - 1)] -join "`n") -match "//.*\ballow\($rule\):?(.*)") { $why = $Matches[1].Trim() }
        if ($why -match '\w+\W+\w+') { continue }
        ++$bad
        'FAIL {0}({1}): {2}' -f [IO.Path]::GetRelativePath($Root, $file.FullName), $first, $lines[$first - 1].Trim()
        if ($null -ne $why) { "    allow($rule) needs its reason after a colon, in a few words." }
        else { '    ' + $say[$rule]; "    If it is right as it stands, end the line with   // allow($rule): why" }
    }
}
if (-not $files) { "FAIL no C++ files under $Root\src"; exit 1 }
if ($bad) { "$bad to put right ($files files)"; exit 1 }
'{0} files: {1} thread starts, each caught; {2} frame numbers compared one or two apart, each with its reason' -f $files, $seen['thread'], $seen['frame-number']
exit 0
