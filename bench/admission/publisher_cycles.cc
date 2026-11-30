// A1 probe: the publisher's cycle as Detent's first_read_phases --publish runs it (a one-knob delta to
// `n0`, a collection every 16), CYCLES times without the 20 ms sleep, over a fresh store of KNOBS knobs
// in NAMESPACES namespaces. Each delta goes through the agent store's admission.
// Usage: admission_publisher NEW_DIR NAMESPACES KNOBS CYCLES
#include "detent_testing/generation_writer.hh"
#include <algorithm>
#include <iostream>
#include <string>

int main(int argc, char **argv) try {
	if (argc != 5)
		throw std::invalid_argument("use NEW_DIR NAMESPACES KNOBS CYCLES");
	const auto namespaces = std::stoull(argv[2]), knobs = std::stoull(argv[3]), cycles = std::stoull(argv[4]);
	std::string json = R"({"schema_version":1,"knobs":{"n0:tick":{"default":0})";
	for (unsigned long long i = 0; i != knobs; ++i)
		json += ",\"n" + std::to_string(i % namespaces) + ":k" + std::to_string(i) + "\":{\"default\":" +
				std::to_string(3 * i + 1) + "}";
	json += "}}";
	std::vector<std::string> names;
	for (unsigned long long j = 0; j != namespaces; ++j)
		names.push_back("n" + std::to_string(j));
	std::sort(names.begin(), names.end());
	detent::testing::GenerationWriter writer(argv[1], detent::testing::GenerationWriter::Layout::PerNamespace);
	writer.publish_json(json);
	for (unsigned long long tick = 1; tick <= cycles; ++tick) {
		writer.publish_delta(names, "n0", {{"n0:tick", std::int64_t(tick)}}, {});
		if (tick % 16 == 0)
			writer.collect();
	}
	std::cout << "{\"revision\":" << writer.revision() << ",\"cycles\":" << cycles << "}\n";
} catch (const std::exception &error) {
	std::cerr << error.what() << '\n';
	return 1;
}
