// Copyright (c) 2026 TXParticleDynamics. Licensed under the MIT License.

#include "Application.hpp"
#include "Project.hpp"
#include <chrono>
#include <print>

//template class tx::impl::OverlayMMW<tx::impl::RingBufferOverlayBase, int>;

using namespace tx::primitives;

// headless simulation

std::unique_ptr<tx::ParticleDynamics::Engine> makeEngine() {
	std::string demoPath;
	{
		tx::JsonDocument doc(tx::readWholeFileText("config/config.json"));
		tx::u32 index = doc.root().find("script");
		if (tx::valid(index) && doc.root().at(index).is_str()) {
			demoPath = doc.root().at(index).get_str_unchecked();
		} else {
			std::cerr << "[Error] Failed to read config.json. Entry \"script\""
			             " does not exist or is not string type.\n";
			return nullptr;
		}
	}
	tx::ParticleDynamics::LuaApplication lua(demoPath);

	std::unique_ptr<tx::ParticleDynamics::Engine> engine;
	lua.configure([&](tx::ParticleDynamics::LuaApplication::EngineArg engineArg,
	                  tx::ParticleDynamics::LuaApplication::RenderEngineArg)
	                  -> tx::ParticleDynamics::EngineCollection {
		engine = std::make_unique<tx::ParticleDynamics::Engine>(
		    engineArg.param, engineArg.config);
		return { engine.get(), nullptr };
	});
	lua.init();
	return engine;
}

void benchmark() {
	std::unique_ptr<tx::ParticleDynamics::Engine> engine = makeEngine();

	std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
	for (u32 j = 0; j < 20; j++) {
		for (u32 i = 0; i < 1000; i++) {
			engine->update();
		}
		std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
		double duration = std::chrono::duration<double, std::milli>(now - start).count();
		std::print("{} / 20 | Average update time: {}ms\n", j, duration / (j * 1000 + 1000));
	}
	std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now();
	double duration = std::chrono::duration<double, std::milli>(end - start).count();
	std::print("Simulation completed in {}ms, with average update time of {}ms\n",
	           duration, duration / 20000.0);
}

constexpr bool Benchmark = false;

int main() {
	if constexpr (Benchmark) {
		benchmark();
		benchmark();
		benchmark();
		benchmark();
	} else {
		return application();
	}
}
