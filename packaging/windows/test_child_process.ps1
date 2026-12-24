# Dot-sourced by the driver tests. A fixture child writes its own PID to a file.
# Windows can give that PID to an unrelated process once the child has exited, so
# a PID match alone does not prove that the child is still running.
function Test-FixtureChildRunning([string]$PidPath) {
    $process = Get-Process -Id ([int](Get-Content -LiteralPath $PidPath -Raw)) -ErrorAction SilentlyContinue
    if ($null -eq $process -or $process.HasExited) { return $false }
    # The child started before it wrote this file. A later start is a reused PID.
    # An unreadable start time still counts as running, so the tests fail closed.
    $startTime = $process.StartTime
    return ($null -eq $startTime -or $startTime.ToUniversalTime() -le (Get-Item -LiteralPath $PidPath).LastWriteTimeUtc)
}
