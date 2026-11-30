// A1 probe: where a ByteAccount's construction goes. Each row is one construction and destruction,
// "row operations=N seconds=S cpu_seconds=C" as Detent's resource_ownership_bench prints it.
#include <allocators/resources.h>
#include <chrono>
#include <ctime>
#include <iostream>
#include <memory>
#include <new>
#include <string_view>

template <class F> void measure(std::string_view name, std::size_t count, F operation) {
	const auto start = std::chrono::steady_clock::now();
	const auto cpu_start = std::clock();
	for (std::size_t i = 0; i < count; ++i)
		operation();
	const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	const double cpu = double(std::clock() - cpu_start) / CLOCKS_PER_SEC;
	std::cout << name << " operations=" << count << " seconds=" << elapsed << " cpu_seconds=" << cpu << '\n';
}

int main() {
	constexpr std::size_t limit = 1024 * 1024, count = 100000;
	using State = allocators::detail::ByteAccountState;
	// The malloc block make_shared<State> takes on macOS (the 128 B per account of resource-adoption's
	// footprint, less the handle's 32 B block).
	constexpr std::size_t block = 96;
	measure("parts-account", count, [&] {
		allocators::ByteAccount account(limit);
		asm volatile("" : : "g"(&account) : "memory");
	});
	measure("parts-make-shared-state", count, [&] {
		auto state = std::make_shared<State>(limit);
		asm volatile("" : : "g"(state.get()) : "memory");
	});
	measure("parts-new-delete-state", count, [&] {
		auto state = new State(limit);
		asm volatile("" : : "g"(state) : "memory");
		delete state;
	});
	measure("parts-operator-new-96", count, [&] {
		auto memory = ::operator new(block);
		asm volatile("" : : "g"(memory) : "memory");
		::operator delete(memory);
	});
	std::cout << "state_bytes=" << sizeof(State) << '\n';
}
