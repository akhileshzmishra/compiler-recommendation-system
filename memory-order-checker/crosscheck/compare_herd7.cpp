// Compare verdicts with herd7 for every order choice in two small patterns.
//
// Usage: compare_herd7 <herd7 binary> <its herd/libdir directory>

#include <memory-order-checker/src/analysis.h>
#include <memory-order-checker/src/model_checker.h>
#include <memory-order-checker/src/parallel.h>
#include <memory-order-checker/src/process.h>
#include <memory-order-checker/src/sites.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <fstream>
#include <print>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using mocheck::Order;

namespace {

constexpr std::array storeOrders{Order::relaxed, Order::release, Order::seq_cst};
constexpr std::array loadOrders{Order::relaxed, Order::acquire, Order::seq_cst};

struct Case {
  std::string d_pattern;
  std::string d_orders;
  std::string d_litmus;
  std::string d_program;
  bool d_oursFails = false;
  bool d_herd7Fails = false;
};

std::string store(char variable, int value, Order order)
{
  return std::format("atomic_store_explicit({}, {}, memory_order_{});", variable, value, name(order));
}

std::string load(std::string_view reg, char variable, Order order)
{
  return std::format("int {} = atomic_load_explicit({}, memory_order_{});", reg, variable, name(order));
}

std::string litmus(std::array<std::string, 2> p0, std::array<std::string, 2> p1, std::string_view bad)
{
  constexpr std::string_view thread = "P{} (atomic_int* x, atomic_int* y) {{\n  {}\n  {}\n}}\n";
  return "C t\n{ }\n" + std::format(thread, 0, p0[0], p0[1]) + std::format(thread, 1, p1[0], p1[1]) +
         std::format("exists ({})\n", bad);
}

std::string message_passing(Order s, Order l)
{
  return std::format(R"(#include <atomic>
#include <cassert>
#include <thread>
int data = 0;
std::atomic<bool> ready{{false}};
int main()
{{
    std::thread producer([] {{
        data = 42;
        ready.store(true, std::memory_order_{});
    }});
    std::thread consumer([] {{
        if (ready.load(std::memory_order_{}))
            assert(data == 42);
    }});
    producer.join();
    consumer.join();
}}
)",
                     name(s), name(l));
}

std::string store_buffering(Order a, Order b, Order c, Order d)
{
  return std::format(R"(#include <atomic>
#include <cassert>
#include <thread>
std::atomic<int> x{{0}}, y{{0}};
int r1 = 0, r2 = 0;
int main()
{{
    std::thread first([] {{
        x.store(1, std::memory_order_{});
        r1 = y.load(std::memory_order_{});
    }});
    std::thread second([] {{
        y.store(1, std::memory_order_{});
        r2 = x.load(std::memory_order_{});
    }});
    first.join();
    second.join();
    assert(r1 == 1 || r2 == 1);
}}
)",
                     name(a), name(b), name(c), name(d));
}

std::vector<Case> all_cases()
{
  std::vector<Case> cases;
  for (Order s : storeOrders)
  {
    for (Order l : loadOrders)
    {
      cases.push_back({"message_passing", std::format("{} {}", name(s), name(l)),
                       litmus({store('x', 42, Order::relaxed), store('y', 1, s)},
                              {load("r0", 'y', l), load("r1", 'x', Order::relaxed)}, "1:r0=1 /\\ 1:r1=0"),
                       message_passing(s, l)});
    }
  }
  for (Order a : storeOrders)
  {
    for (Order b : loadOrders)
    {
      for (Order c : storeOrders)
      {
        for (Order d : loadOrders)
        {
          cases.push_back({"store_buffering", std::format("{} {} {} {}", name(a), name(b), name(c), name(d)),
                           litmus({store('x', 1, a), load("r0", 'y', b)}, {store('y', 1, c), load("r0", 'x', d)},
                                  "0:r0=0 /\\ 1:r0=0"),
                           store_buffering(a, b, c, d)});
        }
      }
    }
  }
  return cases;
}

bool mocheck_fails(const Case &c)
{
  using Status = mocheck::CheckResult::Status;
  const auto r = mocheck::run_genmc(c.d_program, "t.cpp", mocheck::default_flags("t.cpp"), {});
  if (r.d_status == Status::unknown)
  {
    throw std::runtime_error(r.d_detail);
  }
  return r.d_status == Status::fail;
}

bool herd7_fails(const Case &c, const fs::path &file, const std::string &herd7, const std::string &lib)
{
  std::ofstream(file) << c.d_litmus;
  const auto run = mocheck::run_process({herd7, "-set-libdir", lib, "-I", lib, "-model", "rc11.cat", file.string()},
                                        std::chrono::seconds(60));
  if (run.d_output.contains("Observation t Never"))
  {
    return false;
  }
  if (run.d_output.contains("Observation t Sometimes"))
  {
    return true;
  }
  throw std::runtime_error("herd7 gave no answer:\n" + run.d_output);
}

} // namespace

int main(int argc, char **argv)
try
{
  if (argc != 3)
  {
    std::println(stderr, "usage: {} <herd7 binary> <herd/libdir directory>", argv[0]);
    return 64;
  }
  const fs::path dir = fs::temp_directory_path() / std::format("compare-herd7-{}", getpid());
  fs::create_directory(dir);

  std::vector<Case> cases = all_cases();
  std::vector<std::string> errors(cases.size());
  mocheck::parallel_for(cases.size(), std::thread::hardware_concurrency(), [&](std::size_t i) {
    try
    {
      cases[i].d_oursFails = mocheck_fails(cases[i]);
      cases[i].d_herd7Fails = herd7_fails(cases[i], dir / std::format("{}.litmus", i), argv[1], argv[2]);
    }
    catch (const std::exception &e)
    {
      errors[i] = e.what();
    }
  });
  fs::remove_all(dir);
  for (const auto &error : errors)
  {
    if (!error.empty())
    {
      throw std::runtime_error(error);
    }
  }

  bool allAgree = true;
  for (std::string_view pattern : {"message_passing", "store_buffering"})
  {
    int total = 0, agree = 0, canFail = 0;
    for (const Case &c : cases)
    {
      if (c.d_pattern != pattern)
      {
        continue;
      }
      ++total;
      agree += c.d_oursFails == c.d_herd7Fails;
      canFail += c.d_herd7Fails;
      if (c.d_oursFails != c.d_herd7Fails)
      {
        std::println("DISAGREE {} {}: mocheck {}, herd7 {}", c.d_pattern, c.d_orders,
                     c.d_oursFails ? "fails" : "passes", c.d_herd7Fails ? "fails" : "passes");
      }
    }
    std::println("{}: {} of {} agree, {} can fail", pattern, agree, total, canFail);
    allAgree &= agree == total;
  }
  return !allAgree;
}
catch (const std::exception &e)
{
  std::println(stderr, "compare_herd7: {}", e.what());
  return 2;
}
