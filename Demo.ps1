$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Net.Http
$client = [System.Net.Http.HttpClient]::new()
$client.Timeout = [TimeSpan]::FromSeconds(5)

# Каждый показ использует новую папку и свободный локальный порт.
$folder = Join-Path $PSScriptRoot ("demo-data\" + (Get-Date -Format "yyyyMMdd-HHmmss-fff"))
New-Item -ItemType Directory -Path $folder | Out-Null
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start()
$port = $listener.LocalEndpoint.Port
$listener.Stop()
$url = "http://127.0.0.1:$port"
# Используем свежую сборку Visual Studio или готовый файл из архива.
$exe = Get-Item -LiteralPath @(
    (Join-Path $PSScriptRoot 'build\Debug\Lab3.exe')
    (Join-Path $PSScriptRoot 'build\Release\Lab3.exe')
    (Join-Path $PSScriptRoot 'Lab3.exe')
) -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1 -ExpandProperty FullName
if (!$exe) { throw 'Сначала откройте Lab3.sln в Visual Studio и нажмите Ctrl+Shift+B.' }

function Start-WarehouseServer {
    $script:server = Start-Process -FilePath $exe -ArgumentList "$port" -WorkingDirectory $folder -WindowStyle Hidden -PassThru
    for ($i = 0; $i -lt 50; $i++) {
        if ($server.HasExited) { throw 'Не удалось запустить сервер' }
        try {
            $probe = $client.GetAsync("$url/products").GetAwaiter().GetResult()
            $probe.Dispose()
            return
        } catch { Start-Sleep -Milliseconds 100 }
    }
    throw 'Сервер не ответил'
}

function Stop-WarehouseServer {
    if ($server -and !$server.HasExited) {
        $server.Kill()
        $server.WaitForExit()
    }
}

function Invoke-WarehouseApi($method, $path, $body, $expected) {
    $request = [Net.Http.HttpRequestMessage]::new([Net.Http.HttpMethod]::new($method), "$url$path")
    if ($body) {
        $request.Content = [Net.Http.StringContent]::new($body, [Text.Encoding]::UTF8, 'application/json')
    }
    $response = $client.SendAsync($request).GetAwaiter().GetResult()
    $code = [int]$response.StatusCode
    $answer = $response.Content.ReadAsStringAsync().GetAwaiter().GetResult()
    Write-Host "$method $path $body" -ForegroundColor Cyan
    Write-Host "HTTP $code  $answer"
    $request.Dispose()
    $response.Dispose()
    if ($expected -ne $code) { throw "Ожидался код $expected" }
    return ($answer | ConvertFrom-Json)
}

try {
    Start-WarehouseServer
    Write-Host '1. Товар и черновик. Цена за две штуки составляет 5000 рублей.' -ForegroundColor Yellow
    $null = Invoke-WarehouseApi POST /products '{"name":"Чай","price":2500,"stock":3}' 201
    $null = Invoke-WarehouseApi POST /orders '{}' 201
    $null = Invoke-WarehouseApi POST /orders/1/items '{"productId":1,"quantity":2}' 201
    $initial = Invoke-WarehouseApi GET /orders/1/total $null 200
    if ($initial.total -ne 5000) { throw 'Ошибка расчёта' }

    Write-Host '2. Включаем скидку 10%, подтверждаем заказ и пробуем подтвердить снова.' -ForegroundColor Yellow
    $null = Invoke-WarehouseApi PUT /orders/1/discount '{"discount":"amount"}' 200
    $price = Invoke-WarehouseApi GET /orders/1/total $null 200
    $saved = Invoke-WarehouseApi POST /orders/1/confirm '{}' 200
    if ($price.total -ne 4500 -or $saved.total -ne 4500) { throw 'Ошибка скидки' }
    $null = Invoke-WarehouseApi POST /orders/1/confirm '{}' 409

    Write-Host '3. Останавливаем сервер и запускаем заново с тем же файлом.' -ForegroundColor Yellow
    Stop-WarehouseServer
    Start-WarehouseServer
    $order = Invoke-WarehouseApi GET /orders/1 $null 200
    $product = Invoke-WarehouseApi GET /products/1 $null 200
    if ($order.status -ne 'confirmed' -or $order.discount -ne 'amount' -or $order.total -ne 4500 -or $product.stock -ne 1) {
        throw 'Состояние не восстановилось'
    }
    Write-Host 'Проверка пройдена. Заказ подтверждён, сумма 4500 рублей, остаток 1 шт.' -ForegroundColor Green
    Write-Host "Данные демонстрации сохранены в $folder\warehouse.json"
} finally {
    Stop-WarehouseServer
    $client.Dispose()
}
