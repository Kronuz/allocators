#include "allocators/resources.h"
#include "allocators/memory_resource.h"
#include "allocators/allocation.h"
#include <atomic>
#include <iostream>
#include <thread>
#include <vector>
#include <optional>
#include <array>
#include <cstdlib>
#include <memory>
#include <new>
#include <limits>

// Live heap blocks: the orphan checks count the account states the library frees.
std::atomic<long> live_blocks{0};
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define RESOURCES_TEST_TSAN 1
#endif
#endif
#if defined(__SANITIZE_THREAD__) || defined(RESOURCES_TEST_TSAN)
#include <sanitizer/allocator_interface.h>
// TSan's runtime defines operator new and delete, so its allocation hooks count the blocks.
[[maybe_unused]] const int counting = __sanitizer_install_malloc_and_free_hooks(
	[](const volatile void *, std::size_t) { live_blocks.fetch_add(1, std::memory_order_relaxed); },
	[](const volatile void *) { live_blocks.fetch_sub(1, std::memory_order_relaxed); });
#else
void *operator new(std::size_t bytes) {
	if (auto memory = std::malloc(bytes ? bytes : 1)) {
		live_blocks.fetch_add(1, std::memory_order_relaxed);
		return memory;
	}
	throw std::bad_alloc();
}
void operator delete(void *memory) noexcept {
	if (!memory) return;
	live_blocks.fetch_sub(1, std::memory_order_relaxed);
	std::free(memory);
}
void operator delete(void *memory, std::size_t) noexcept { operator delete(memory); }
#endif

using namespace allocators;
namespace {
void check(bool condition) {
	if (!condition) throw std::runtime_error("resource invariant failed");
}
struct alignas(256) Aligned { char value[256]; };
void reservations() {
	using V = ResourceVector<2>;
	const V hard{{200, 20}};
	ReservationBook<2> book(hard, V{{20, 2}});
	std::array<std::optional<Reservation<2>>, 8> slots;
	V model_used{{20, 2}}, model_reserved{};
	std::uint32_t random = 17;
	for (unsigned turn = 0; turn < 10000; ++turn) {
		random = random * 1664525u + 1013904223u;
		auto &slot = slots[(random >> 8) % slots.size()];
		const V amount{{(random >> 16) % 25, (random >> 24) % 3}};
		if (!slot) {
			slot = book.try_reserve(amount, hard);
			if (slot) model_reserved = model_reserved.added(amount);
		} else if (random % 3 == 0) {
			const auto previous = slot->peak();
			if (book.try_grow(*slot, amount, hard)) {
				model_reserved = model_reserved.subtracted(previous).added(slot->peak());
			} else check(previous == slot->peak());
		} else if (random % 3 == 1) {
			model_reserved = model_reserved.subtracted(slot->peak());
			book.cancel(*slot);
			slot.reset();
		} else {
			const auto effects = slot->peak();
			model_reserved = model_reserved.subtracted(effects);
			book.settle(*slot, effects);
			model_used = model_used.added(effects);
			slot.reset();
		}
		if (random % 7 == 0) {
			const V credit{{model_used.values[0] / 2, model_used.values[1] / 2}};
			book.reclaim(credit);
			model_used = model_used.subtracted(credit);
		}
		check(book.used() == model_used && book.reserved() == model_reserved && !book.abandoned());
		check(book.used().added(book.reserved()).fits(hard));
	}
	for (auto &slot : slots) if (slot) { book.cancel(*slot); slot.reset(); }
	check(book.reserved() == V{});
	{
		// recount: a census replaces used, raises the peak with the live reservations, keeps over-quota debt.
		ReservationBook<2> counted(hard, V{{10, 1}});
		auto held = counted.try_reserve(V{{30, 3}}, hard);
		check(held.has_value() && counted.peak() == (V{{40, 4}}));
		counted.recount(V{{50, 2}});
		check(counted.used() == (V{{50, 2}}) && counted.reserved() == (V{{30, 3}}) && counted.peak() == (V{{80, 5}}));
		counted.cancel(*held);
		counted.recount(V{{5, 0}});
		check(counted.used() == (V{{5, 0}}) && counted.reserved() == V{} && counted.peak() == (V{{80, 5}}));
		counted.recount(V{{250, 30}});
		check(counted.used() == (V{{250, 30}}) && !counted.try_reserve(V{{1, 0}}, hard));
		constexpr auto top = std::numeric_limits<std::uint64_t>::max();
		ReservationBook<2> wide(V{{top, top}});
		auto one = wide.try_reserve(V{{1, 0}}, wide.hard());
		bool overflowed = false;
		try { wide.recount(V{{top, 0}}); } catch (const std::overflow_error &) { overflowed = true; }
		check(one.has_value() && overflowed && wide.used() == (V{{top, 0}}) && wide.peak() == (V{{1, 0}}));
		check(!wide.try_reserve(V{{0, 1}}, wide.hard()));
		wide.cancel(*one);
	}
	ReservationBook<2> over(hard, V{{201, 21}});
	check(!over.try_reserve(V{}, hard));
	over.reclaim(V{{1, 1}});
	{ auto debt = over.try_reserve(V{}, hard); check(debt.has_value()); }
	check(over.abandoned() && !over.try_reserve(V{}, hard));
	ReservationBook<2> atomic(hard, V{{100, 10}});
	auto atomic_held = atomic.try_reserve(V{{50, 5}}, hard);
	check(atomic_held.has_value());
	const auto atomic_used = atomic.used(), atomic_reserved = atomic.reserved();
	try { atomic.settle(*atomic_held, V{{1, 1}}, V{{1, 11}}); check(false); }
	catch (const std::invalid_argument &) {}
	check(atomic.used() == atomic_used && atomic.reserved() == atomic_reserved && bool(*atomic_held));
	atomic.cancel(*atomic_held);
	ReservationBook<2> explicit_abandon(hard);
	auto lost = explicit_abandon.try_reserve(V{{50, 5}}, hard);
	check(lost.has_value());
	const auto lost_peak = lost->peak();
	lost->abandon();
	check(!bool(*lost) && lost->peak() == lost_peak && explicit_abandon.reserved() == lost_peak && explicit_abandon.abandoned());
	ReservationBook<2> abandoned(hard);
	{ auto debt = abandoned.try_reserve(V{{50, 5}}, hard); check(debt.has_value()); }
	check(abandoned.abandoned() && abandoned.reserved() == V{{50, 5}});
	check(!abandoned.try_reserve(V{{1, 1}}, hard));
	ReservationBook<2> pressure(hard);
	auto held = pressure.try_reserve(V{{100, 10}}, hard);
	check(held.has_value());
	const auto before = pressure.reserved();
	check(!pressure.try_grow(*held, V{{150, 15}}, V{{49, 5}}));
	check(before == pressure.reserved() && before == held->peak());
	try { book.cancel(*held); check(false); } catch (const std::invalid_argument &) {}
	try { pressure.settle(*held, V{{101, 10}}); check(false); }
	catch (const std::invalid_argument &) {}
	check(pressure.reserved() == before);
	pressure.cancel(*held);
	try { pressure.cancel(*held); check(false); } catch (const std::invalid_argument &) {}
}
void hierarchy() {
	auto parent = std::make_shared<ByteAccount>(100);
	auto child = std::make_shared<ByteAccount>(parent, 80);
	auto held = parent->admit(90);
	try { auto failed = child->admit(11); check(false); }
	catch (const ResourcePressure &) {}
	check(child->used() == 0 && child->peak() == 0 && parent->used() == 90);
	held.reset();
	auto charge = child->admit(80);
	check(parent->used() == 80 && child->used() == 80 && child->peak() == 80);
	child.reset();
	check(parent->used() == 80);
	charge.reset();
	check(parent->used() == 0);
	ByteCharge survivor;
	{ ByteAccount local(16); survivor = local.admit(16); }
	survivor.reset();
	std::unique_ptr<PagedStorage> pages;
	{ ByteAccount local(4096); pages = std::make_unique<PagedStorage>(local, 128); }
	(void)pages->allocate(256);
	pages.reset();
	{
		// absorb: charges of one account refund together; another account's are refused and refunded.
		auto ledger = std::make_shared<ByteAccount>(100);
		ByteAccount other(100), alias = ledger->share();
		auto charged = ledger->admit(10);
		charged.absorb(alias.admit(30));
		check(charged.bytes() == 40 && ledger->used() == 40);
		ByteCharge empty;
		empty.absorb(ledger->admit(5));
		empty.absorb(ByteCharge{});
		check(empty.bytes() == 5 && ledger->used() == 45);
		bool refused = false;
		try { charged.absorb(other.admit(1)); } catch (const std::invalid_argument &) { refused = true; }
		check(refused && charged.bytes() == 40 && other.used() == 0);
		ledger.reset();
		charged.reset();
		check(empty.bytes() == 5);
		empty.reset();
		check(empty.bytes() == 0);
	}
}
void concurrency() {
	auto root = std::make_shared<ByteAccount>(32);
	auto left = std::make_shared<ByteAccount>(root, 32);
	auto right = std::make_shared<ByteAccount>(root, 32);
	std::atomic<bool> failed{false};
	std::vector<std::thread> workers;
	for (unsigned i = 0; i < 8; ++i) workers.emplace_back([&, i] {
		for (unsigned n = 0; n < 10000; ++n) {
			try { auto charge = (i % 2 ? left : right)->admit(8);
				if (root->used() > 32) failed = true;
			} catch (const ResourcePressure &) {}
		}
	});
	for (auto &worker : workers) worker.join();
	workers.clear();
	check(!failed && root->used() == 0 && left->used() == 0 && right->used() == 0);
	check(root->peak() <= 32);
}
void ownership() {
	auto account = std::make_shared<ByteAccount>(1024 * 1024);
	auto resource = make_charged_resource(account);
	std::weak_ptr<std::pmr::memory_resource> weak_resource = resource;
	auto owned = std::allocate_shared<Aligned>(OwnedAllocator<Aligned>(AllocationContext(resource)));
	check(reinterpret_cast<std::uintptr_t>(owned.get()) % alignof(Aligned) == 0);
	std::weak_ptr<Aligned> weak = owned;
	resource.reset();
	owned.reset();
	check(!weak_resource.expired() && account->used() > 0);
	weak.reset();
	check(weak_resource.expired() && account->used() > 0);
	weak_resource.reset();
	check(account->used() == 0);
	const auto previous = account->used();
	ChargedAllocator<int> allocator(account, [](std::size_t) -> void * { return nullptr; });
	try { (void)allocator.allocate(1); check(false); } catch (const std::bad_alloc &) {}
	check(account->used() == previous);
	struct ConstructorFailure {};
	struct Failed { Failed() { throw ConstructorFailure{}; } };
	try { auto failed = make_charged_owner<Failed>(account, std::malloc, std::free); check(false); }
	catch (const ConstructorFailure &) {}
	check(account->used() == previous);
	auto pmr = make_charged_resource(account);
	const auto bootstrap = account->used();
	try { (void)pmr->allocate(std::numeric_limits<std::size_t>::max(), 4096); check(false); }
	catch (const std::bad_alloc &) {}
	check(account->used() == bootstrap);
	pmr.reset();
	check(account->used() == previous);
}
// An account's state lives while a handle or a charged byte refers to it (docs/perf/resource-admission-cost.md).
// The last handle and the last refund race at every level of a depth-8 chain; every state is freed once.
void orphans() {
	using Chain = std::vector<std::shared_ptr<ByteAccount>>;
	const auto chain = [] {
		Chain accounts{std::make_shared<ByteAccount>(std::size_t(1) << 30)};
		while (accounts.size() < ByteAccount::maximum_depth)
			accounts.push_back(std::make_shared<ByteAccount>(accounts.back(), std::size_t(1) << 30));
		return accounts;
	};
	constexpr unsigned threads = 4, charges = 16;
	{
		// Thread creation's own blocks (the C library's per-thread state, cached with the stacks) settle first.
		std::vector<std::thread> warm;
		for (unsigned t = 0; t < threads; ++t) warm.emplace_back([] {});
		for (auto &thread : warm) thread.join();
	}
	const auto base = live_blocks.load();
	for (std::size_t level = 1; level <= ByteAccount::maximum_depth; ++level) {
		// A charge keeps its state and every ancestor's; the deeper states go with their handles.
		auto accounts = chain();
		auto charge = accounts[level - 1]->admit(8);
		Chain().swap(accounts);
		check(live_blocks.load() - base == long(level));
		charge.reset();
		check(live_blocks.load() == base);
	}
	{
		// A zero-byte charge names its state without keeping it.
		ByteCharge empty;
		{ ByteAccount local(16); empty = local.admit(0); }
		check(live_blocks.load() == base && empty.bytes() == 0);
		empty.reset();
	}
	for (std::size_t level = 1; level <= ByteAccount::maximum_depth; ++level) {
		for (unsigned round = 0; round < 64; ++round) {
			{
			auto accounts = chain();
			auto leaf = accounts[level - 1];
			std::vector<std::vector<ByteCharge>> held(threads);
			std::vector<std::unique_ptr<ByteAccount>> handles;
			for (auto &mine : held) {
				for (unsigned i = 0; i < charges; ++i) mine.push_back(leaf->admit(1 + i));
				handles.emplace_back(new ByteAccount(leaf->share()));
			}
			std::atomic<unsigned> ready{0};
			std::atomic<bool> go{false};
			std::vector<std::thread> workers;
			for (unsigned t = 0; t < threads; ++t) workers.emplace_back([&, t] {
				auto &mine = held[t];
				auto handle = std::move(handles[t]);
				++ready;
				while (!go.load(std::memory_order_acquire)) {}
				for (unsigned i = 0; i + 1 < charges; i += 2) {
					mine[i].absorb(std::move(mine[i + 1]));
					if (handle && i % 4 == 0) mine[i].absorb(handle->admit(1));
					if (i == charges / 2) handle.reset();
					mine[i].reset();
				}
			});
			while (ready.load() != threads) {}
			go.store(true, std::memory_order_release);
			accounts.clear();
			leaf.reset();
			for (auto &worker : workers) worker.join();
			}
			check(live_blocks.load() == base);
		}
	}
}
// The 2^63 - 1 ceiling keeps ORPHAN out of `used`: no account admits past it, whatever its limit.
void ceiling() {
	constexpr std::size_t top = std::size_t(1) << 63, highest = top - 1;
	constexpr std::size_t unlimited = std::numeric_limits<std::size_t>::max();
	const auto refused = [](auto admit) {
		try { (void)admit(); } catch (const ResourcePressure &) { return true; }
		return false;
	};
	ByteAccount account(unlimited);
	check(account.limit() == unlimited);
	auto charge = account.admit(highest);
	check(account.used() == highest && account.peak() == highest);
	check(refused([&] { return account.admit(1); }) && account.used() == highest);
	charge.reset();
	check(account.used() == 0);
	check(refused([&] { return account.admit(top); }));
	check(refused([&] { return account.admit(unlimited); }));
	check(account.used() == 0 && account.peak() == highest);
	auto parent = std::make_shared<ByteAccount>(unlimited);
	auto exact = std::make_shared<ByteAccount>(parent, highest);
	auto all = exact->admit(highest);
	check(exact->used() == highest && parent->used() == highest);
	check(refused([&] { return parent->admit(1); }));
	all.reset();
	check(exact->used() == 0 && parent->used() == 0);
	ByteAccount at_top(top);
	check(at_top.limit() == top);
	check(refused([&] { return at_top.admit(top); }));
	auto most = at_top.admit(highest);
	check(at_top.used() == highest);
	most.reset();
	auto half = account.admit(highest / 2 + 1);
	check(refused([&] { return account.admit(highest / 2 + 1); }));
	auto rest = account.admit(highest / 2);
	check(account.used() == highest);
	half.reset();
	rest.reset();
	check(account.used() == 0);
}
// Each memory order on a free path, by an interleaving whose only happens-before edge is the one
// that order provides; threads sequence through relaxed flags. TSan reports a weakened order.
void wait_for(const std::atomic<bool> &flag) {
	while (!flag.load(std::memory_order_relaxed)) std::this_thread::yield();
}
void orders() {
	constexpr std::size_t limit = 1 << 20;
	for (unsigned round = 0; round < 50; ++round) {
		{ // The leaf refund's acquire: a non-last refund reads the chain, the last refund frees it.
			auto root = std::make_shared<ByteAccount>(limit);
			auto leaf = std::make_shared<ByteAccount>(root, limit);
			auto first = leaf->admit(4), last = leaf->admit(4);
			leaf.reset();
			root.reset();
			std::atomic<bool> done{false};
			std::thread refunder([&, charge = std::move(first)]() mutable {
				charge.reset();
				done.store(true, std::memory_order_relaxed);
			});
			wait_for(done);
			last.reset();
			refunder.join();
		}
		{ // fetch_or's acquire: a refund to zero, then the last handle finds 0 and frees.
			auto root = std::make_shared<ByteAccount>(limit);
			auto leaf = std::make_shared<ByteAccount>(root, limit);
			auto charge = leaf->admit(4);
			root.reset();
			std::atomic<bool> done{false};
			std::thread refunder([&, charge = std::move(charge)]() mutable {
				charge.reset();
				done.store(true, std::memory_order_relaxed);
			});
			wait_for(done);
			leaf.reset();
			refunder.join();
		}
		{ // The handle decrement's acquire: a non-last handle reads the state, the last one frees.
			auto root = std::make_shared<ByteAccount>(limit);
			auto leaf = std::make_shared<ByteAccount>(root, limit);
			root.reset();
			std::unique_ptr<ByteAccount> share(new ByteAccount(leaf->share()));
			std::atomic<bool> done{false};
			std::size_t seen = 0;
			std::thread holder([&, share = std::move(share)]() mutable {
				seen = share->limit();
				share.reset();
				done.store(true, std::memory_order_relaxed);
			});
			wait_for(done);
			leaf.reset();
			holder.join();
			check(seen == limit);
		}
		{ // fetch_or's release: the last handle reads the state and orphans it, the last refund frees.
			auto leaf = std::make_unique<ByteAccount>(limit);
			auto charge = leaf->admit(4);
			std::atomic<bool> done{false};
			std::size_t seen = 0;
			std::thread owner([&, leaf = std::move(leaf)]() mutable {
				seen = leaf->limit();
				leaf.reset();
				done.store(true, std::memory_order_relaxed);
			});
			wait_for(done);
			charge.reset();
			owner.join();
			check(seen == limit);
		}
		{ // A child's hold keeps its parent while another thread drops the parent's other handle.
			auto root = std::make_shared<ByteAccount>(limit);
			std::unique_ptr<ByteAccount> share(new ByteAccount(root->share()));
			std::atomic<bool> done{false};
			std::thread dropper([&, share = std::move(share)]() mutable {
				(void)share->limit();
				share.reset();
				done.store(true, std::memory_order_relaxed);
			});
			auto child = std::make_shared<ByteAccount>(root, 1 << 10);
			root.reset();
			wait_for(done);
			auto charge = child->admit(8);
			child.reset();
			charge.reset();
			dropper.join();
		}
	}
}
}
int main() {
	reservations(); hierarchy(); concurrency(); ownership(); orphans(); ceiling(); orders();
	std::cout << "resource hierarchy, concurrent rollback, ownership, ceiling and order checks passed\n";
}
