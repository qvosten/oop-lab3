#include <algorithm>
#include <charconv>
#include <climits>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http.hpp>
#include <boost/json/src.hpp>

namespace net = boost::asio;
namespace http = boost::beast::http;
namespace json = boost::json;
using tcp = net::ip::tcp;
using Request = http::request<http::string_body>;
using Response = http::response<http::string_body>;


struct Product {
    int id;
    std::string name;
    int price;
    int stock;
};

struct Item {
    int id;
    int orderId;
    int productId;
    int quantity;
};

struct Order {
    int id;
    std::vector<Item> items;
    std::string discount = "none";
    bool confirmed = false;
    long long total = 0;
};

struct Data {
    std::vector<Product> products;
    std::vector<Order> orders;
    int nextProduct = 1;
    int nextOrder = 1;
    int nextItem = 1;
};

struct Invalid : std::runtime_error { using runtime_error::runtime_error; };
struct Missing : std::runtime_error { using runtime_error::runtime_error; };
struct Conflict : std::runtime_error { using runtime_error::runtime_error; };


class Discount {
public:
    virtual int percent(long long sum, long long quantity) const = 0;
    virtual ~Discount() = default;
};

class NoDiscount : public Discount {
public:
    int percent(long long, long long) const override {
        return 0;
    }
};

class AmountDiscount : public Discount {
public:
    int percent(long long sum, long long) const override {
        return sum >= 5000 ? 10 : 0;
    }
};

class QuantityDiscount : public Discount {
public:
    int percent(long long, long long quantity) const override {
        return quantity >= 20 ? 15 : 0;
    }
};

const Discount& discountFor(const std::string& name) {
    static const NoDiscount none;
    static const AmountDiscount amount;
    static const QuantityDiscount quantity;

    if (name == "none") return none;
    if (name == "amount") return amount;
    if (name == "quantity") return quantity;
    throw Invalid("Unknown discount. Use none, amount or quantity");
}


class Warehouse {
    Data data;
    Order& draft(int id);

public:
    Warehouse() = default;
    explicit Warehouse(const Data& initial) : data(initial) {}
    const Data& state() const { return data; }

    const Product& product(int id) const;
    Product addProduct(const std::string& name, int price, int stock);
    Product editProduct(int id, const std::string& name, int price, int stock);
    void deleteProduct(int id);

    const Order& order(int id) const;
    Order addOrder(const std::string& discount = "none");
    Order changeDiscount(int orderId, const std::string& discount);
    void deleteOrder(int id);
    Item addItem(int orderId, int productId, int quantity);
    Item editItem(int orderId, int itemId, int quantity);
    void deleteItem(int orderId, int itemId);

    long long total(int orderId) const;
    Order confirm(int orderId);
};

static auto& byId(auto& list, int id) {
    for (auto& element : list) {
        if (element.id == id) return element;
    }
    throw Missing("Object not found");
}

static void checkProduct(const std::string& name, int price, int stock) {
    if (name.find_first_not_of(" \t\r\n") == std::string::npos)
        throw Invalid("Product name is required");
    if (price < 0 || stock < 0)
        throw Invalid("Price and stock must be non-negative");
}

const Product& Warehouse::product(int id) const {
    return byId(data.products, id);
}

Product Warehouse::addProduct(const std::string& name, int price, int stock) {
    checkProduct(name, price, stock);
    Product p{data.nextProduct++, name, price, stock};
    data.products.push_back(p);
    return p;
}

Product Warehouse::editProduct(int id, const std::string& name, int price, int stock) {
    checkProduct(name, price, stock);
    Product& p = byId(data.products, id);
    p = {id, name, price, stock};
    return p;
}

void Warehouse::deleteProduct(int id) {
    product(id);
    for (const Order& o : data.orders) {
        for (const Item& item : o.items) {
            if (item.productId == id)
                throw Conflict("Product is used in an order");
        }
    }
    std::erase_if(data.products, [id](const Product& p) { return p.id == id; });
}

const Order& Warehouse::order(int id) const {
    return byId(data.orders, id);
}

Order& Warehouse::draft(int id) {
    Order& o = byId(data.orders, id);
    if (o.confirmed) throw Conflict("Order is already confirmed");
    return o;
}

Order Warehouse::addOrder(const std::string& discount) {
    discountFor(discount);
    Order o{data.nextOrder++, {}, discount};
    data.orders.push_back(o);
    return o;
}

Order Warehouse::changeDiscount(int orderId, const std::string& discount) {
    Order& o = draft(orderId);
    discountFor(discount);
    o.discount = discount;
    return o;
}

void Warehouse::deleteOrder(int id) {
    draft(id);
    std::erase_if(data.orders, [id](const Order& o) { return o.id == id; });
}

Item Warehouse::addItem(int orderId, int productId, int quantity) {
    Order& o = draft(orderId);
    product(productId);
    if (quantity <= 0) throw Invalid("Quantity must be positive");
    for (const Item& item : o.items) {
        if (item.productId == productId)
            throw Conflict("Product is already in this order");
    }
    Item item{data.nextItem++, orderId, productId, quantity};
    o.items.push_back(item);
    return item;
}

Item Warehouse::editItem(int orderId, int itemId, int quantity) {
    Order& o = draft(orderId);
    if (quantity <= 0) throw Invalid("Quantity must be positive");
    Item& item = byId(o.items, itemId);
    item.quantity = quantity;
    return item;
}

void Warehouse::deleteItem(int orderId, int itemId) {
    auto& items = draft(orderId).items;
    byId(items, itemId);
    std::erase_if(items, [itemId](const Item& item) { return item.id == itemId; });
}

long long Warehouse::total(int orderId) const {
    const Order& o = order(orderId);
    if (o.confirmed) return o.total;

    long long sum = 0;
    long long quantity = 0;
    for (const Item& item : o.items) {
        long long cost = 1LL * product(item.productId).price * item.quantity;
        if (cost > std::numeric_limits<long long>::max() - sum)
            throw Invalid("Order total is too large");
        sum += cost;
        quantity += item.quantity;
    }

    const Discount& strategy = discountFor(o.discount);
    int toPay = 100 - strategy.percent(sum, quantity);
    return (sum / 100) * toPay + (sum % 100) * toPay / 100;
}

Order Warehouse::confirm(int orderId) {
    Order& o = draft(orderId);
    if (o.items.empty()) throw Conflict("Order is empty");

    for (const Item& item : o.items) {
        if (product(item.productId).stock < item.quantity)
            throw Conflict("Not enough stock for product " + std::to_string(item.productId));
    }

    o.total = total(orderId);
    for (const Item& item : o.items)
        byId(data.products, item.productId).stock -= item.quantity;
    o.confirmed = true;
    return o;
}


class Storage {
public:
    virtual Data load() const = 0;
    virtual void save(const Data& data) const = 0;
    virtual ~Storage() = default;
};

class JsonFile : public Storage {
    std::string path;

public:
    explicit JsonFile(const std::string& file) : path(file) {}
    Data load() const override;
    void save(const Data& data) const override;
};

json::object toJson(const Product& p) {
    return {{"id", p.id}, {"name", p.name}, {"price", p.price}, {"stock", p.stock}};
}

json::object toJson(const Item& item) {
    return {{"id", item.id}, {"orderId", item.orderId},
            {"productId", item.productId}, {"quantity", item.quantity}};
}

json::array toArray(const auto& list) {
    json::array array;
    for (const auto& element : list) array.push_back(toJson(element));
    return array;
}

json::object toJson(const Order& o) {
    return {{"id", o.id}, {"status", o.confirmed ? "confirmed" : "draft"},
            {"discount", o.discount},
            {"total", o.confirmed ? json::value(o.total) : json::value(nullptr)},
            {"items", toArray(o.items)}};
}

void JsonFile::save(const Data& data) const {
    json::object root{
        {"nextProduct", data.nextProduct}, {"nextOrder", data.nextOrder},
        {"nextItem", data.nextItem}, {"products", toArray(data.products)},
        {"orders", toArray(data.orders)}
    };

    std::string temp = path + ".tmp";
    std::ofstream out(temp, std::ios::binary);
    out << json::serialize(root);
    out.close();
    if (!out) throw std::runtime_error("Cannot write data file");
    std::filesystem::rename(temp, path);
}

Data JsonFile::load() const {
    if (!std::filesystem::exists(path)) return {};
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open data file");
    std::ostringstream text;
    text << in.rdbuf();
    json::value root = json::parse(text.str());

    Data data;
    data.nextProduct = root.at("nextProduct").to_number<int>();
    data.nextOrder = root.at("nextOrder").to_number<int>();
    data.nextItem = root.at("nextItem").to_number<int>();
    for (const auto& p : root.at("products").as_array()) {
        data.products.push_back({p.at("id").to_number<int>(),
            std::string(p.at("name").as_string()),
            p.at("price").to_number<int>(), p.at("stock").to_number<int>()});
    }
    for (const auto& entry : root.at("orders").as_array()) {
        Order o;
        o.id = entry.at("id").to_number<int>();
        if (entry.as_object().contains("discount"))
            o.discount = std::string(entry.at("discount").as_string());
        discountFor(o.discount);
        o.confirmed = entry.at("status").as_string() == "confirmed";
        if (o.confirmed) o.total = entry.at("total").to_number<long long>();
        for (const auto& i : entry.at("items").as_array()) {
            o.items.push_back({i.at("id").to_number<int>(), o.id,
                i.at("productId").to_number<int>(), i.at("quantity").to_number<int>()});
        }
        data.orders.push_back(o);
    }
    return data;
}


using Status = http::status;
using Method = http::verb;

static std::vector<std::string> splitPath(const std::string& path) {
    if (path.empty() || path.front() != '/') throw Invalid("Invalid path");
    std::istringstream input(path.substr(1));
    std::vector<std::string> parts;
    std::string part;
    while (std::getline(input, part, '/')) {
        if (part.empty()) throw Invalid("Invalid path");
        parts.push_back(part);
    }
    return parts;
}

static int readId(const std::string& text) {
    int id = 0;
    const char* end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, id);
    if (result.ec != std::errc{} || result.ptr != end || id <= 0)
        throw Invalid("Expected a positive id");
    return id;
}

static int number(const json::object& body, const char* key) {
    const auto* value = body.if_contains(key);
    if (!value || !value->is_int64() || value->as_int64() < 0 || value->as_int64() > INT_MAX)
        throw Invalid(std::string("Expected a non-negative integer: ") + key);
    return static_cast<int>(value->as_int64());
}

static std::string text(const json::object& body, const char* key) {
    const auto* value = body.if_contains(key);
    if (!value || !value->is_string()) throw Invalid(std::string("Expected a string: ") + key);
    return std::string(value->as_string());
}

static Response reply(Status status, const json::value& value) {
    Response response{status, 11};
    response.set(http::field::content_type, "application/json; charset=utf-8");
    response.body() = json::serialize(value);
    response.prepare_payload();
    return response;
}

static Response wrongMethod() {
    return reply(Status::method_not_allowed, {{"error", "Method not allowed"}});
}

using Path = std::vector<std::string>;

static Response products(Warehouse& w, Method method, const Path& path, const json::object& body) {
    const auto n = path.size();
    if (n > 2) throw Missing("Unknown route");
    int id = n == 2 ? readId(path[1]) : 0;
    if (method == Method::get) {
        if (n == 1) return reply(Status::ok, toArray(w.state().products));
        return reply(Status::ok, toJson(w.product(id)));
    }
    if ((n == 1 && method == Method::post) || (n == 2 && method == Method::put)) {
        if (body.size() != 3) throw Invalid("Expected name, price and stock");
        auto name = text(body, "name");
        int price = number(body, "price");
        int stock = number(body, "stock");
        if (n == 1) return reply(Status::created, toJson(w.addProduct(name, price, stock)));
        return reply(Status::ok, toJson(w.editProduct(id, name, price, stock)));
    }
    if (n == 2 && method == Method::delete_) {
        w.deleteProduct(id);
        return reply(Status::ok, {{"deleted", true}});
    }
    return wrongMethod();
}

static Response orders(Warehouse& w, Method method, const Path& path, const json::object& body) {
    const auto n = path.size();
    int id = n >= 2 ? readId(path[1]) : 0;
    if (n == 1) {
        if (method == Method::get) return reply(Status::ok, toArray(w.state().orders));
        if (method == Method::post) {
            if (body.size() > 1) throw Invalid("Expected only discount");
            auto discount = body.empty() ? "none" : text(body, "discount");
            return reply(Status::created, toJson(w.addOrder(discount)));
        }
    } else if (n == 2) {
        if (method == Method::get) return reply(Status::ok, toJson(w.order(id)));
        if (method == Method::delete_) {
            w.deleteOrder(id);
            return reply(Status::ok, {{"deleted", true}});
        }
    } else if (n == 3 && path[2] == "discount") {
        if (method == Method::put) {
            if (body.size() != 1) throw Invalid("Expected discount");
            return reply(Status::ok, toJson(w.changeDiscount(id, text(body, "discount"))));
        }
    } else if (n == 3 && path[2] == "total") {
        if (method == Method::get) return reply(Status::ok, {{"total", w.total(id)}});
    } else if (n == 3 && path[2] == "confirm") {
        if (method == Method::post) {
            if (!body.empty()) throw Invalid("Confirmation takes no arguments");
            return reply(Status::ok, toJson(w.confirm(id)));
        }
    } else if (n == 3 && path[2] == "items") {
        if (method == Method::get) return reply(Status::ok, toArray(w.order(id).items));
        if (method == Method::post) {
            if (body.size() != 2) throw Invalid("Expected productId and quantity");
            Item item = w.addItem(id, number(body, "productId"), number(body, "quantity"));
            return reply(Status::created, toJson(item));
        }
    } else if (n == 4 && path[2] == "items") {
        int itemId = readId(path[3]);
        if (method == Method::put) {
            if (body.size() != 1) throw Invalid("Expected quantity");
            return reply(Status::ok, toJson(w.editItem(id, itemId, number(body, "quantity"))));
        }
        if (method == Method::delete_) {
            w.deleteItem(id, itemId);
            return reply(Status::ok, {{"deleted", true}});
        }
    } else {
        throw Missing("Unknown route");
    }
    return wrongMethod();
}

static Response route(Warehouse& w, Method method, const Path& path, const json::object& body) {
    if (path.empty()) {
        if (method != Method::get) return wrongMethod();
        return reply(Status::ok, {{"resources", {"/products", "/orders"}}});
    }
    if (path[0] == "products") return products(w, method, path, body);
    if (path[0] == "orders") return orders(w, method, path, body);
    throw Missing("Unknown route");
}

Response handle(const Request& request, Warehouse& warehouse, const Storage& storage) {
    try {
        auto parts = splitPath(std::string(request.target()));
        json::object body;
        if (!request.body().empty()) {
            boost::system::error_code error;
            auto value = json::parse(request.body(), error);
            if (error || !value.is_object()) throw Invalid("Expected a JSON object");
            body = value.as_object();
        }
        if (request.method() == Method::get)
            return route(warehouse, request.method(), parts, body);

        Warehouse copy = warehouse;
        Response result = route(copy, request.method(), parts, body);
        if (result.result_int() < 300) {
            storage.save(copy.state());
            warehouse = std::move(copy);
        }
        return result;
    } catch (const Invalid& e) {
        return reply(Status::bad_request, {{"error", e.what()}});
    } catch (const Missing& e) {
        return reply(Status::not_found, {{"error", e.what()}});
    } catch (const Conflict& e) {
        return reply(Status::conflict, {{"error", e.what()}});
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return reply(Status::internal_server_error, {{"error", "Server error"}});
    }
}


static void runServer(int port) {
    if (port < 0 || port > 65535) throw Invalid("Invalid port");
    JsonFile storage("warehouse.json");
    Warehouse warehouse(storage.load());

    net::io_context context;
    tcp::endpoint address(net::ip::address_v4::loopback(), static_cast<unsigned short>(port));
    tcp::acceptor server(context, address);
    std::cout << "Warehouse API  http://127.0.0.1:" << server.local_endpoint().port()
              << "/products\nPress Ctrl+C to stop." << std::endl;

    while (true) {
        tcp::socket socket = server.accept();
        boost::beast::flat_buffer buffer;
        Request request;
        boost::system::error_code error;
        http::read(socket, buffer, request, error);
        if (error == http::error::end_of_stream) continue;

        Response response;
        if (error) {
            response.result(error == http::error::body_limit
                ? http::status::payload_too_large : http::status::bad_request);
            response.set(http::field::content_type, "application/json");
            response.body() = R"({"error":"Invalid HTTP request"})";
            response.prepare_payload();
        } else {
            response = handle(request, warehouse, storage);
        }
        response.keep_alive(false);
        http::write(socket, response, error);
        socket.shutdown(tcp::socket::shutdown_send, error);
    }
}

int main(int argc, char* argv[]) {
    try {
        if (argc > 2) throw Invalid("Usage: Lab3.exe [port]");
        int port = 8080;
        if (argc == 2) {
            std::string arg = argv[1];
            port = (arg == "0") ? 0 : readId(arg);
        }
        runServer(port);
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << '\n';
        return 1;
    }
}
