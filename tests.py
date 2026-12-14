"""Проверки склада через HTTP. Запуск из папки проекта: py tests.py"""

import json
import subprocess
import tempfile
import unittest
from http.client import HTTPConnection
from pathlib import Path
from urllib.parse import urlsplit


def find_server():
    """Берём самую свежую сборку Visual Studio или готовый EXE из архива."""
    folder = Path(__file__).resolve().parent
    files = [folder / "Lab3.exe", folder / "build/Debug/Lab3.exe",
             folder / "build/Release/Lab3.exe"]
    found = [file for file in files if file.is_file()]
    if not found:
        raise FileNotFoundError("Откройте Lab3.sln и нажмите Ctrl+Shift+B.")
    return max(found, key=lambda file: file.stat().st_mtime)


class WarehouseTests(unittest.TestCase):
    def setUp(self):
        # Перед каждым тестом создаём новый склад в отдельной папке.
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        print(f"\n{self.shortDescription()}", flush=True)
        self.server = None
        self.addCleanup(self.stop_server)
        self.start_server()

    def start_server(self):
        # Порт 0 означает, что свободный порт выберет операционная система.
        self.server = subprocess.Popen(
            [str(find_server()), "0"], cwd=self.folder,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT
        )
        line = self.server.stdout.readline().decode().strip()
        if not line.startswith("Warehouse API"):
            self.fail(f"Сервер не запустился. Пересоберите Lab3.sln. Ответ: {line}")
        self.port = urlsplit(line.split()[-1]).port

    def stop_server(self):
        if self.server is None:
            return
        if self.server.poll() is None:
            self.server.terminate()
            self.server.wait(timeout=5)
        self.server.stdout.close()
        self.server = None

    def request(self, method, path, data=None, expected=200):
        """Отправляем HTTP-запрос, сверяем код ответа и возвращаем данные из JSON."""
        body = None if data is None else json.dumps(data).encode()
        connection = HTTPConnection("127.0.0.1", self.port, timeout=5)
        try:
            connection.request(method, path, body, {"Content-Type": "application/json"})
            response = connection.getresponse()
            result = json.loads(response.read())
        finally:
            connection.close()

        if expected >= 400 or response.status != expected:
            self.check(f"HTTP {method} {path} {data or ''}".strip(), expected, response.status)
        if expected >= 400:
            self.assertTrue(result.get("error"), "Нужна причина отказа")
        return result

    def check(self, description, expected, actual):
        status = "ПРОЙДЕНО" if actual == expected else "НЕ ПРОЙДЕНО"
        print(f"  Исходные данные: {description}")
        print(f"  Ожидалось: {expected} | Получено: {actual} | {status}", flush=True)
        self.assertEqual(actual, expected, description)

    # В каждом тесте первый заказ имеет номер 1.
    def product(self, name, price, stock):
        data = {"name": name, "price": price, "stock": stock}
        return self.request("POST", "/products", data, 201)["id"]

    def order(self):
        self.request("POST", "/orders", {}, 201)

    def add(self, product_id, quantity):
        data = {"productId": product_id, "quantity": quantity}
        self.request("POST", "/orders/1/items", data, 201)

    def total(self):
        return self.request("GET", "/orders/1/total")["total"]

    def test_01_draft(self):
        """1. Изменение цены, количества и состава черновика"""
        tea = self.product("Чай", 100, 8)
        self.order()
        self.add(tea, 2)
        self.check("2 пачки чая по 100 руб.", 200, self.total())
        self.request("PUT", "/products/1", {"name": "Чай", "price": 120, "stock": 8})
        self.check("Цена выросла до 120 руб.", 240, self.total())
        self.request("PUT", "/orders/1/items/1", {"quantity": 3})
        self.check("Количество выросло до 3", 360, self.total())
        self.request("DELETE", "/orders/1/items/1")
        self.check("Удалена единственная позиция", 0, self.total())

    def test_02_references(self):
        """2. Дубликат товара и удаление связанных объектов"""
        tea = self.product("Чай", 100, 8)
        self.order()
        self.add(tea, 2)
        self.request("POST", "/orders/1/items", {"productId": tea, "quantity": 1}, 409)
        self.request("DELETE", "/products/1", expected=409)
        self.check("Дубликат отклонён, сумма прежняя", 200, self.total())
        self.request("DELETE", "/orders/1")
        self.request("DELETE", "/products/1")
        self.check("Удалили черновик", [], self.request("GET", "/orders"))
        self.check("Теперь можно удалить чай", [], self.request("GET", "/products"))

    def test_03_confirm(self):
        """3. Подтверждение фиксирует сумму и списывает товар один раз"""
        tea = self.product("Чай", 100, 5)
        self.order()
        self.add(tea, 3)
        order = self.request("POST", "/orders/1/confirm")
        self.check("Заказ подтверждён", "confirmed", order["status"])
        self.check("Было 5 пачек, купили 3", 2, self.request("GET", "/products/1")["stock"])
        self.request("PUT", "/products/1", {"name": "Чай", "price": 200, "stock": 2})
        self.check("Цена удвоилась после покупки", 300, self.total())
        self.request("POST", "/orders/1/confirm", expected=409)
        self.request("PUT", "/orders/1/items/1", {"quantity": 4}, 409)
        self.request("DELETE", "/orders/1/items/1", expected=409)
        self.request("DELETE", "/orders/1", expected=409)
        self.request("DELETE", "/products/1", expected=409)
        self.check("Повторного списания нет", 2, self.request("GET", "/products/1")["stock"])

    def test_04_shortage(self):
        """4. Если молока не хватает, чай тоже не списывается"""
        tea = self.product("Чай", 100, 5)
        milk = self.product("Молоко", 80, 1)
        self.order()
        self.add(tea, 3)
        self.add(milk, 2)
        self.request("POST", "/orders/1/confirm", expected=409)
        self.check("Чай: было 5, заказали 3", 5, self.request("GET", "/products/1")["stock"])
        self.check("Молоко: было 1, заказали 2", 1, self.request("GET", "/products/2")["stock"])
        order = self.request("GET", "/orders/1")
        self.check("Статус после отказа", "draft", order["status"])
        self.check("Сумма ещё не зафиксирована", None, order["total"])

    def test_05_validation(self):
        """5. Некорректные данные, неизвестный товар и пустой заказ"""
        self.request("POST", "/products", {"name": "Чай", "price": -1, "stock": 2}, 400)
        self.request("POST", "/products", {"name": "Чай", "price": 10, "stock": -1}, 400)
        tea = self.product("Чай", 10, 2)
        self.order()
        self.request("POST", "/orders/1/items", {"productId": tea, "quantity": 0}, 400)
        self.request("POST", "/orders/1/items", {"productId": 99, "quantity": 1}, 404)
        self.request("POST", "/orders/1/confirm", expected=409)
        self.request("PATCH", "/products/1", expected=405)

    def test_06_restart(self):
        """6. После перезапуска сохраняются заказ, остаток и номера"""
        tea = self.product("Чай", 2500, 3)
        self.order()
        self.add(tea, 2)
        self.request("POST", "/orders/1/confirm")
        self.stop_server()
        self.start_server()  # Та же папка и тот же warehouse.json.
        order = self.request("GET", "/orders/1")
        self.check("Статус после перезапуска", "confirmed", order["status"])
        self.check("Итог 5000 руб.", 5000, order["total"])
        self.check("Остаток чая", 1, self.request("GET", "/products/1")["stock"])
        self.check("Номер следующего товара", 2, self.product("Кофе", 200, 1))

    def test_07_save_error(self):
        """7. Ошибка записи не меняет ни склад в памяти, ни файл"""
        self.product("Чай", 100, 5)
        file = self.folder / "warehouse.json"
        before = file.read_bytes()
        # Занимаем имя временного файла папкой. Записать файл уже нельзя.
        (self.folder / "warehouse.json.tmp").mkdir()
        self.request("DELETE", "/products/1", expected=500)
        self.check("Товар остался на складе", "Чай", self.request("GET", "/products/1")["name"])
        self.check("Содержимое файла не изменилось", True, file.read_bytes() == before)


if __name__ == "__main__":
    unittest.main(verbosity=0)
