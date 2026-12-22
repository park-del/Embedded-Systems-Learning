param(
    [string]$BuildDir = "build\pc-tests"
)

$ErrorActionPreference = "Stop"

$root = Resolve-Path (Join-Path $PSScriptRoot "..")
$build = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $root $BuildDir }
New-Item -ItemType Directory -Force -Path $build | Out-Null

function Initialize-MsvcEnvironment {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path -LiteralPath $vswhere)) { return }

    $installPath = (& $vswhere -latest -property installationPath 2>$null |
                    Where-Object { Test-Path -LiteralPath $_ } |
                    Select-Object -Last 1)
    if ($installPath) {
        $vcvars = Join-Path $installPath "VC\Auxiliary\Build\vcvars64.bat"
    }
    if (-not $vcvars -or -not (Test-Path -LiteralPath $vcvars)) {
        $vcvars = Get-ChildItem "${env:ProgramFiles(x86)}\Microsoft Visual Studio" `
                    -Filter vcvars64.bat -Recurse -ErrorAction SilentlyContinue |
                  Select-Object -First 1 -ExpandProperty FullName
    }
    if (-not (Test-Path -LiteralPath $vcvars)) { return }

    # vcvars64.bat 只能在 cmd 进程内设置环境；读取 set 输出后同步回当前 PowerShell。
    $vcvarsCommand = 'call "' + $vcvars + '" >nul && set'
    & cmd.exe /d /c $vcvarsCommand | ForEach-Object {
        $separator = $_.IndexOf("=")
        if ($separator -gt 0) {
            $name = $_.Substring(0, $separator)
            $value = $_.Substring($separator + 1)
            [Environment]::SetEnvironmentVariable($name, $value, "Process")
        }
    }
}

function Find-Compiler {
    $gcc = Get-Command gcc -ErrorAction SilentlyContinue
    if ($gcc) { return @{ Kind = "gcc"; Command = $gcc.Source } }

    # Fallback for common MSYS2/MinGW install locations: gcc may be installed but not on PATH.
    # Its bin directory must also be prepended to PATH, otherwise cc1.exe/as.exe fail silently
    # because their runtime DLLs cannot be located.
    $mingwCandidates = @(
        "E:\msys64\mingw64\bin\gcc.exe",
        "C:\msys64\mingw64\bin\gcc.exe",
        "D:\msys64\mingw64\bin\gcc.exe",
        "C:\ProgramData\mingw64\mingw64\bin\gcc.exe"
    )
    foreach ($candidate in $mingwCandidates) {
        if (Test-Path -LiteralPath $candidate) {
            return @{ Kind = "gcc"; Command = $candidate; Path = (Split-Path -Parent $candidate) }
        }
    }

    $clang = Get-Command clang -ErrorAction SilentlyContinue
    if ($clang) { return @{ Kind = "clang"; Command = $clang.Source } }

    $cl = Get-Command cl -ErrorAction SilentlyContinue
    if ($cl) { return @{ Kind = "cl"; Command = $cl.Source } }

    $zig = Get-Command zig -ErrorAction SilentlyContinue
    if ($zig) { return @{ Kind = "zig"; Command = $zig.Source } }

    $vcvars = Get-ChildItem "${env:ProgramFiles(x86)}\Microsoft Visual Studio" `
                -Filter vcvars64.bat -Recurse -ErrorAction SilentlyContinue |
              Select-Object -First 1 -ExpandProperty FullName
    if ($vcvars) { return @{ Kind = "cl-batch"; VcVars = $vcvars } }

    return $null
}

$compiler = Find-Compiler
if (-not $compiler) {
    Write-Error "No PC C compiler found. Install gcc, clang, MSVC cl, or zig to run tests."
}

if ($compiler.Path) {
    $env:PATH = $compiler.Path + ";" + $env:PATH
}

$include = Join-Path $root "App\Inc"
$sharedInclude = Join-Path $root "Shared"

function Invoke-TestBuild {
    param(
        [string]$Name,
        [string[]]$Sources,
        [string[]]$Defines = @(),
        [string[]]$ExtraIncludes = @(),
        [string[]]$ExtraOptions = @()
    )

    $exe = Join-Path $build "$Name.exe"
    $gnuDefines = @($Defines | ForEach-Object { "-D$_" })
    $msvcDefines = @($Defines | ForEach-Object { "/D$_" })
    $gnuIncludes = @("-I", $include, "-I", $sharedInclude)
    foreach ($extra in $ExtraIncludes) {
        $gnuIncludes += @("-I", $extra)
    }
    $msvcIncludes = @("/I", $include, "/I", $sharedInclude)
    foreach ($extra in $ExtraIncludes) {
        $msvcIncludes += @("/I", $extra)
    }

    switch ($compiler.Kind) {
        "gcc" {
            & $compiler.Command -std=c11 -Wall -Wextra -Werror @gnuDefines @gnuIncludes @Sources @ExtraOptions -o $exe
        }
        "clang" {
            & $compiler.Command -std=c11 -Wall -Wextra -Werror @gnuDefines @gnuIncludes @Sources @ExtraOptions -o $exe
        }
        "cl" {
            & $compiler.Command /nologo /utf-8 /W4 /WX @msvcDefines @msvcIncludes @Sources /Fe:$exe
        }
        "cl-batch" {
            $sourceText = $Sources -join " "
            $defineText = $msvcDefines -join " "
            $includeText = $msvcIncludes -join " "
            $commandLine = 'call "' + $compiler.VcVars +
                           '" >nul && cl /nologo /utf-8 /W4 /WX ' +
                           $defineText + ' ' + $includeText + ' ' +
                           $sourceText + ' /Fe:' + $exe
            & cmd.exe /d /c $commandLine
        }
        "zig" {
            & $compiler.Command cc -std=c11 -Wall -Wextra -Werror @gnuDefines @gnuIncludes @Sources @ExtraOptions -o $exe
        }
    }

    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }

    & $exe
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }
}

Invoke-TestBuild "test_crc" @(
    (Join-Path $root "tests\pc\test_crc.c"),
    (Join-Path $root "App\Core\gw_crc.c")
)

Invoke-TestBuild "test_data_model" @(
    (Join-Path $root "tests\pc\test_data_model.c"),
    (Join-Path $root "App\Core\gw_data_model.c")
)

Invoke-TestBuild "test_v3_protocol" @(
    (Join-Path $root "tests\pc\test_v3_protocol.c"),
    (Join-Path $root "App\Core\gw_v3_protocol.c"),
    (Join-Path $root "App\Core\gw_crc.c")
)

Invoke-TestBuild "test_offline_store" @(
    (Join-Path $root "tests\pc\test_offline_store.c"),
    (Join-Path $root "App\Core\gw_offline_store.c"),
    (Join-Path $root "App\Core\gw_crc.c")
)

Invoke-TestBuild "test_ext_sram_contract" @(
    (Join-Path $root "tests\pc\test_ext_sram_contract.c"),
    (Join-Path $root "App\Drivers\bsp_ext_sram.c")
) @("GW_HOST_TEST=1")

Invoke-TestBuild "test_inmp441_decode" @(
    (Join-Path $root "tests\pc\test_inmp441_decode.c"),
    (Join-Path $root "App\Drivers\gw_inmp441_decode.c")
)

Invoke-TestBuild "test_audio_ring" @(
    (Join-Path $root "tests\pc\test_audio_ring.c"),
    (Join-Path $root "App\Services\audio_ring.c")
) @("GW_HOST_TEST=1")

Invoke-TestBuild "test_audio_block_pool" @(
    (Join-Path $root "tests\pc\test_audio_block_pool.c"),
    (Join-Path $root "App\Services\audio_block_pool.c")
) @("GW_HOST_TEST=1")

Invoke-TestBuild "test_audio_event_format" @(
    (Join-Path $root "tests\pc\test_audio_event_format.c"),
    (Join-Path $root "App\Services\audio_event_format.c"),
    (Join-Path $root "App\Core\gw_crc.c")
)

Invoke-TestBuild "test_audio_event_recorder" @(
    (Join-Path $root "tests\pc\test_audio_event_recorder.c"),
    (Join-Path $root "App\Services\audio_event_recorder.c"),
    (Join-Path $root "App\Services\audio_ring.c"),
    (Join-Path $root "App\Core\gw_crc.c")
) @("GW_HOST_TEST=1")

Invoke-TestBuild "test_sha256" @(
    (Join-Path $root "tests\pc\test_sha256.c"),
    (Join-Path $root "App\Core\gw_sha256.c")
)

Invoke-TestBuild "test_ota_protocol" @(
    (Join-Path $root "tests\pc\test_ota_protocol.c"),
    (Join-Path $root "App\Core\gw_ota_protocol.c"),
    (Join-Path $root "App\Core\gw_crc.c")
)

Invoke-TestBuild "test_ota_manager" @(
    (Join-Path $root "tests\pc\test_ota_manager.c"),
    (Join-Path $root "App\Core\gw_ota_manager.c"),
    (Join-Path $root "App\Core\gw_ota_protocol.c"),
    (Join-Path $root "App\Core\gw_sha256.c"),
    (Join-Path $root "App\Core\gw_crc.c")
)

Invoke-TestBuild "test_ota_metadata" @(
    (Join-Path $root "tests\pc\test_ota_metadata.c"),
    (Join-Path $root "App\Core\gw_ota_metadata.c"),
    (Join-Path $root "App\Core\gw_crc.c")
)

Invoke-TestBuild "test_mqtt_rx" @(
    (Join-Path $root "tests\pc\test_mqtt_rx.c"),
    (Join-Path $root "App\Core\gw_mqtt_rx.c")
)

Invoke-TestBuild "test_ota_transport" @(
    (Join-Path $root "tests\pc\test_ota_transport.c"),
    (Join-Path $root "App\Core\gw_ota_transport.c"),
    (Join-Path $root "App\Core\gw_ota_manager.c"),
    (Join-Path $root "App\Core\gw_ota_protocol.c"),
    (Join-Path $root "App\Core\gw_sha256.c"),
    (Join-Path $root "App\Core\gw_crc.c")
)

Invoke-TestBuild "test_ota_store" @(
    (Join-Path $root "tests\pc\test_ota_store.c"),
    (Join-Path $root "App\Core\gw_ota_storage.c"),
    (Join-Path $root "App\Core\gw_ota_transport.c"),
    (Join-Path $root "App\Core\gw_ota_manager.c"),
    (Join-Path $root "App\Core\gw_ota_protocol.c"),
    (Join-Path $root "App\Core\gw_ota_metadata.c"),
    (Join-Path $root "App\Core\gw_sha256.c"),
    (Join-Path $root "App\Core\gw_crc.c")
)

Invoke-TestBuild "test_ota_recovery" @(
    (Join-Path $root "tests\pc\test_ota_recovery.c"),
    (Join-Path $root "App\Core\gw_ota_recovery.c"),
    (Join-Path $root "App\Core\gw_ota_storage.c"),
    (Join-Path $root "App\Core\gw_ota_metadata.c"),
    (Join-Path $root "App\Core\gw_sha256.c"),
    (Join-Path $root "App\Core\gw_crc.c")
)

# Bootloader install/rollback state machine. It is compiled from Bootloader/Core so the host
# test exercises the exact same decision tree the device runs.
Invoke-TestBuild "test_boot_ota" @(
    (Join-Path $root "tests\pc\test_boot_ota.c"),
    (Join-Path $root "Bootloader\Core\boot_ota.c"),
    (Join-Path $root "Bootloader\Core\boot_vector.c"),
    (Join-Path $root "App\Core\gw_ota_storage.c"),
    (Join-Path $root "App\Core\gw_ota_metadata.c"),
    (Join-Path $root "App\Core\gw_sha256.c"),
    (Join-Path $root "App\Core\gw_crc.c")
) @() @((Join-Path $root "Bootloader\Core"))

# ESP8266 AT response parsing. The real App/Core/gw_esp8266.c is compiled against a minimal
# HAL stub in tests/pc/host_stm32 (the real CMSIS headers do not survive -Werror on a 64-bit
# host). This locks the contract that a binary reply such as an MQTT CONNACK, which contains
# 0x00 bytes, must not blind the token matcher. That regression made every MQTT interaction
# time out in the field and is reproduced by this test when the stub is reverted.
Invoke-TestBuild "test_esp8266_at_parser" @(
    (Join-Path $root "tests\pc\test_esp8266_at_parser.c"),
    (Join-Path $root "App\Core\gw_esp8266.c"),
    (Join-Path $root "App\Core\gw_mqtt_rx.c"),
    (Join-Path $root "App\Core\gw_v3_protocol.c"),
    (Join-Path $root "App\Core\gw_crc.c")
) @("GW_HOST_TEST=1", "GW_ESP_RX_BLOCKING_WAIT=0") @((Join-Path $root "tests\pc\host_stm32"))




# Compile the actual RTOS wait path with a deterministic scheduler/ISR test double.
Invoke-TestBuild "test_esp8266_rx_wait" @(
    (Join-Path $root "tests\pc\test_esp8266_rx_wait.c"),
    (Join-Path $root "App\Core\gw_esp8266.c"),
    (Join-Path $root "App\Core\gw_mqtt_rx.c"),
    (Join-Path $root "App\Core\gw_v3_protocol.c"),
    (Join-Path $root "App\Core\gw_crc.c")
) @("GW_HOST_TEST=1", "GW_ESP_RX_BLOCKING_WAIT=1") @(
    (Join-Path $root "tests\pc\host_stm32"),
    (Join-Path $root "tests\pc\host_freertos")
)

# OLED page-diff rendering against a model of SSD1306 page/column writes.
Invoke-TestBuild "test_oled_dirty" @(
    (Join-Path $root "tests\pc\test_oled_dirty.c"),
    (Join-Path $root "App\Drivers\gw_ssd1306.c")
) @() @((Join-Path $root "tests\pc\host_oled"))

# Compile the actual production sender with a simulated ESP callback.
$appSource = [IO.File]::ReadAllText((Join-Path $root 'App\Core\gw_gateway_app.c')).Replace("`r`n", "`n")
$begin = $appSource.IndexOf('static gw_status_t gateway_audio_publish_next_chunk(void)')
$end = $appSource.IndexOf('static gw_status_t gateway_vibration_publish_next_chunk(void)', $begin)
if ($begin -lt 0 -or $end -le $begin) { throw 'Audio sender extraction failed' }
[IO.File]::WriteAllText((Join-Path $build 'audio_upload_under_test.inc'), $appSource.Substring($begin, $end - $begin), [Text.UTF8Encoding]::new($false))
$helperBegin = $appSource.IndexOf('static uint32_t gateway_audio_cycles(void)')
$helperEnd = $appSource.IndexOf('static uint32_t gateway_audio_pcm_be_crc32(', $helperBegin)
[IO.File]::WriteAllText((Join-Path $build 'audio_ack_under_test.inc'), $appSource.Substring($helperBegin, $helperEnd - $helperBegin), [Text.UTF8Encoding]::new($false))
$networkBegin = $appSource.IndexOf('        if ((g_gateway_mqtt_status == GW_OK) && (s_v3_registered != 0u) &&' + "`n" + '            (s_audio_capture_active != 0u))')
$networkEnd = $appSource.IndexOf('        if ((g_gateway_mqtt_status == GW_OK) && (s_v3_registered != 0u) &&' + "`n" + '            (s_vibration_capture_active != 0u))', $networkBegin)
if ($networkBegin -lt 0 -or $networkEnd -le $networkBegin) { throw 'Audio network route extraction failed' }
[IO.File]::WriteAllText((Join-Path $build 'audio_network_under_test.inc'), $appSource.Substring($networkBegin, $networkEnd-$networkBegin), [Text.UTF8Encoding]::new($false))
Invoke-TestBuild 'test_audio_window' @(
    (Join-Path $root 'tests\pc\test_audio_window.c'),
    (Join-Path $root 'App\Services\audio_upload_window.c')
) -ExtraIncludes @((Join-Path $root 'App\Services'))
Invoke-TestBuild 'test_audio_upload' @(
    (Join-Path $root 'tests\pc\test_audio_upload.c'),
    (Join-Path $root 'App\Core\gw_v3_protocol.c'),
    (Join-Path $root 'App\Core\gw_crc.c'),
    (Join-Path $root 'App\Services\audio_upload_window.c')
) -Defines @('GW_HOST_TEST=1', 'GW_AUDIO_UPLOAD_WINDOW=1') -ExtraIncludes @($build, (Join-Path $root 'App\Services'))
Invoke-TestBuild 'test_audio_upload_window4' @(
    (Join-Path $root 'tests\pc\test_audio_upload.c'),
    (Join-Path $root 'App\Core\gw_v3_protocol.c'),
    (Join-Path $root 'App\Core\gw_crc.c'),
    (Join-Path $root 'App\Services\audio_upload_window.c')
) -Defines @('GW_HOST_TEST=1', 'GW_AUDIO_UPLOAD_WINDOW=4') -ExtraIncludes @($build, (Join-Path $root 'App\Services'))

Invoke-TestBuild 'test_signal_protocol' @(
    (Join-Path $root 'tests\pc\test_signal_protocol.c'),
    (Join-Path $root 'App\Services\gw_signal_protocol.c'),
    (Join-Path $root 'App\Core\gw_v3_protocol.c'),
    (Join-Path $root 'App\Core\gw_crc.c')
)

# CMSIS numerical tests use the original DSP C functions; only core instructions
# and the assembler bit reversal are replaced for the host architecture.
if ($compiler.Kind -in @('gcc', 'clang')) {
    $cmsisSources = @((Get-ChildItem (Join-Path $root 'ThirdParty\CMSIS-DSP\Source') -Recurse -Filter '*.c').FullName)
    Invoke-TestBuild 'test_audio_dsp' (@(
        (Join-Path $root 'tests\pc\test_audio_dsp.c'),
        (Join-Path $root 'tests\pc\cmsis_bitreversal_host.c'),
        (Join-Path $root 'App\Services\gw_audio_dsp.c')
    ) + $cmsisSources) -Defines @('ARM_MATH_CM0') -ExtraIncludes @(
        (Join-Path $root 'ThirdParty\CMSIS-DSP\Include'),
        (Join-Path $root 'tests\pc\host_dsp')
    ) -ExtraOptions @('-O2', '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
                     '-Wno-pointer-to-int-cast', '-Wno-int-to-pointer-cast', '-lm')
} else { Write-Warning 'CMSIS host numerical test requires GCC or Clang; Keil build is independent.' }

Invoke-TestBuild 'test_vibration_features' @(
    (Join-Path $root 'tests\pc\test_vibration_features.c'),
    (Join-Path $root 'App\Services\gw_vibration_features.c')
) -ExtraOptions @('-lm')

Invoke-TestBuild 'test_signal_window' @(
    (Join-Path $root 'tests\pc\test_signal_window.c'),
    (Join-Path $root 'App\Services\gw_signal_window.c'),
    (Join-Path $root 'App\Services\gw_vibration_features.c')
) -ExtraOptions @('-lm')

Invoke-TestBuild 'test_fusion_detect' @(
    (Join-Path $root 'tests\pc\test_fusion_detect.c'),
    (Join-Path $root 'App\Services\gw_fusion_detect.c')
) -ExtraOptions @('-lm')

exit 0
