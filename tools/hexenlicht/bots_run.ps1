# Runs a deathmatch server without players for a set game time and reports
# its errors: the repeatable match test for the bots (E11). The server is
# hexenlicht.exe -dedicated (no window, no Vulkan; a console window shows).
# Without -Bots the map runs empty. -Bots n adds n bots with the bot_add
# command and expects them to be playing at the end.
# The server steps 0.05 s of game time per frame, as fast as the engine's
# 72 frames per second allow (about 3 times real time); -RealTime runs it at
# a dedicated server's normal speed, with the same steps.
# Passes (exit code 0) when the match reached its end on the map, the
# expected bots were there and the log has no errors; otherwise 1.
# The game data folder is -Data, else $env:HEXENLICHT_DATA, else
# Hexenlicht-data next to the repository; the log is its debug_h2.log (each
# run overwrites it). The build is build\<preset>\bin, or -Bin.
# See docs/hexenlicht/TESTING.md, "Bot matches (11.2)".
param([string]$Map = 'ravdm1', [ValidateRange(1, 120)][int]$Minutes = 10,
      [ValidateRange(0, 16)][int]$Bots = 0, [ValidateRange(2, 16)][int]$Slots = 8,
      [switch]$RealTime, [switch]$Portals, [switch]$Release, [string]$Data = '', [string]$Bin = '')
$repo = Split-Path (Split-Path $PSScriptRoot)
if (-not $Data) { $Data = if ($env:HEXENLICHT_DATA) { $env:HEXENLICHT_DATA } else { Join-Path (Split-Path $repo) 'Hexenlicht-data' } }
$preset = if ($Release) { 'windows-release' } else { 'windows-debug' }
if (-not $Bin) { $Bin = Join-Path $repo "build\$preset\bin" }
$exe = Join-Path $Bin 'hexenlicht.exe'
if (-not (Test-Path $exe)) { "FAIL: $exe is missing: build the $preset preset, or pass -Bin"; exit 1 }
if (-not (Test-Path (Join-Path $Data 'data1\pak0.pak'))) {
	"FAIL: no data1\pak0.pak in $Data`: pass your game data folder with -Data (docs\hexenlicht\SETUP.md)"; exit 1
}
if ($Bots -gt $Slots) { "FAIL: $Bots bots need more than $Slots player slots: raise -Slots"; exit 1 }
$Data = (Resolve-Path $Data).Path

# The match: a wait is one frame, so 1200 of them are a minute at 0.05 s.
$tick = if ($RealTime) { '0.05' } else { '0.014' }	# 0.014: just over the engine's shortest frame, 1/72 s
$w = @('wait') * 10 -join ';'
$cfg = @("sys_ticrate $tick", 'host_framerate 0.05', 'coop 0', 'deathmatch 1', 'timelimit 0', 'fraglimit 0', 'noexit 1',
	"alias br10 `"$w`"", "alias br100 `"$(@('br10') * 10 -join ';')`"", "alias brmin `"$(@('br100') * 12 -join ';')`"",
	"map $Map", 'br10')
$cfg += @('bot_add', 'br10') * $Bots
$cfg += @('brmin') * $Minutes
if ($Bots) { $cfg += "edict $Slots" }	# the first bot's fields: bots take the last slots first
$cfg += @('status', 'echo BOTS_RUN END', 'quit')
$cfgFile = Join-Path $Data 'data1\bots_run.cfg'
$logFile = Join-Path $Data 'debug_h2.log'
if (Test-Path $logFile) { Remove-Item $logFile -ErrorAction Stop }
[IO.File]::WriteAllText($cfgFile, ($cfg -join "`n") + "`n")

$argList = "-dedicated $Slots -ip 127.0.0.1 -condebug -heapsize 32768"	# this PC only: nobody joins from the network
if ($Portals) { $argList += ' -portals' }
$argList += ' +exec bots_run.cfg'
$limit = $Minutes * 90 + 60	# seconds; -RealTime needs a little over 60 a minute
$ended = 'quit'
$clock = [Diagnostics.Stopwatch]::StartNew()
$p = Start-Process $exe -ArgumentList $argList -WorkingDirectory $Data -PassThru
$null = $p.Handle	# without it PowerShell may lose the exit code
try {
	while (-not $p.WaitForExit(500)) {
		# after a fatal error the server waits a minute for Enter, without its
		# map it idles through the match: don't
		if ((Test-Path $logFile) -and (Select-String -Path $logFile -Pattern "FATAL ERROR|^Couldn't spawn server" -Quiet)) { $ended = 'fatal error or no map'; break }
		if ($clock.Elapsed.TotalSeconds -gt $limit) { $ended = "stopped after $limit s"; break }
	}
} finally {
	if (-not $p.HasExited) { $p.Kill(); $p.WaitForExit() }
	Remove-Item $cfgFile
}

$log = @(if (Test-Path $logFile) { Get-Content $logFile })
$problems = @()
if ($ended -ne 'quit') { $problems += "the server didn't quit by itself: $ended" }
elseif ($p.ExitCode -ne 0) { $problems += "exit code $($p.ExitCode)" }
if (-not $log) { $problems += "no log ($logFile)" }
if (-not ($log -match '^BOTS_RUN END')) { $problems += 'the match did not reach its end' }
$mapAtEnd = if (($log -match '^map: ' | Select-Object -Last 1) -match '^map:\s+(\S+)') { $Matches[1] } else { 'none' }
$status = ($log | Select-String -Pattern '^players: ' | Select-Object -Last 1).LineNumber
$players = if ($status) { @($log[($status - 1)..($log.Count - 1)] -match '^#\d+\s').Count } else { 0 }	# a line per player
if ($mapAtEnd -ne $Map) { $problems += "the map at the end is $mapAtEnd, not $Map" }
if ($log -match '^Unknown command "bot_add"') { $problems += 'this build has no bots (no bot_add command)' }
elseif ($players -ne $Bots) { $problems += "$players players at the end, not $Bots" }
# The scoreboard after a level stays until a person's button ends it, so bots
# alone would idle there: it freezes the players (movetype 0, not printed).
$edict = ($log | Select-String -Pattern '^EDICT ' | Select-Object -Last 1).LineNumber
if ($Bots -and $players -and $edict -and $status -and -not ($log[$edict..($status - 1)] -match '^movetype ')) {
	$problems += 'the match ended early: the players are on the scoreboard'
}
$errors = @($log -match "FATAL ERROR|Host_Error|^Couldn't spawn server|^couldn't exec|^Unknown command|: overflow")
$warnings = @($log -match '^warning')

"$Map, $Minutes min of game time, $Bots bots: $([int]$clock.Elapsed.TotalSeconds) s"
if ($status) { $log[($status - 1)..($log.Count - 1)] | Where-Object { $_ -and $_ -notmatch '^BOTS_RUN' } }
$fatal = ($log | Select-String -Pattern 'Host_Error|FATAL ERROR' | Select-Object -First 1).LineNumber
if ($fatal) { '  before the error:'; $log[([Math]::Max(0, $fatal - 41))..($fatal - 1)] | ForEach-Object { "    $_" } }	# a game script's call stack
$errors | ForEach-Object { "  error: $_" }
$warnings | Group-Object | ForEach-Object { "  warning ($($_.Count)x): $($_.Name)" }
$problems | ForEach-Object { "  problem: $_" }
"log: $logFile"
if ($problems -or $errors) { 'FAIL'; exit 1 }
'PASS'
exit 0
