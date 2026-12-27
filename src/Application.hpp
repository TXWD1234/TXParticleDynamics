// Copyright (c) 2026 TXParticleDynamics. Licensed under the MIT License.

#pragma once
#include "Project.hpp"
#include "tx/impl/io_file.hpp"
#include "tx/impl/framework/accessor.hpp"
#include "tx/impl/framework/window.hpp"
#include "render_engine.hpp"
#include "lua_application.hpp"
#include "tx/impl/geometry.hpp"
#include "tx/json.h"
#include "tx/game.h"
#include <GLFW/glfw3.h>
#include <iostream>
#include <optional>

using namespace tx::primitives;

class Application {
public:
	Application()
	    : framework(gm::FrameworkParameters{
	          .Window{},
	          .MainLoop{},
	          .Render{ .EnableDepthTest = false, .EnableVSync = false } }) {
		if (!init()) throw std::runtime_error(
			"Failed to initialize Application.");
	}

	void run() {
		framework.run([this]() { update(); },
		              [this]() { render(); },
		              gm::StatManager::ReportFunc);
	}

private:
	bool init() {
		framework.input().onKey(
		    [this](gm::InputKey key, gm::InputAction action, gm::InputMod mod) {
			    if (action == gm::InputAction::Release) return;
			    switch (key) {
			    case gm::InputKey::Space: m_paused = !m_paused; break;
			    case gm::InputKey::Left:
				    framework.setTickRate(std::max(
				        1.0, framework.getTickRate() -
				                 ((tx::enumval(mod) & tx::enumval(gm::InputMod::Control)) ? 30.0 : 1.0)));
				    std::cout << framework.getTickRate() << '\n';
				    break;
			    case gm::InputKey::Right:
				    framework.setTickRate(
				        framework.getTickRate() +
				        ((tx::enumval(mod) & tx::enumval(gm::InputMod::Control)) ? 30.0 : 1.0));
				    std::cout << framework.getTickRate() << '\n';
				    break;
			    default: break;
			    }
		    });
		//framework.window().onResize(
		//    [this](uvec2 dimension) { gm.resize(dimension); });

		std::string demoPath;
		{
			tx::JsonDocument doc(tx::readWholeFileText("config/config.json"));
			tx::u32 index = doc.root().find("script");
			if (tx::valid(index) && doc.root().at(index).is_str()) {
				demoPath = doc.root().at(index).get_str_unchecked();
			} else {
				std::cerr << "[Error] Failed to read config.json. Entry \"script\""
				             " does not exist or is not string type.\n";
				return false;
			}
		}
		lua.emplace(demoPath);
		lua->configure([this](tx::ParticleDynamics::LuaApplication::EngineArg engineArg,
		                      tx::ParticleDynamics::LuaApplication::RenderEngineArg reArg)
		                   -> tx::ParticleDynamics::EngineCollection {
			engine.emplace(engineArg.param, engineArg.config);
			re.emplace(reArg.param, reArg.config,
			           tx::gm::impl::FrameworkAccessor::window(framework)->handle);
			return { &engine.value(), &re.value() };
		});
		lua->init();

		dbre.emplace();
		if (!dbre) return false;

		return true;


		return true;
	}

	gm::Framework framework;
	std::optional<tx::ParticleDynamics::Engine> engine;
	std::optional<tx::ParticleDynamics::RenderEngine> re;
	std::optional<tx::ParticleDynamics::LuaApplication> lua;

	std::optional<tx::ParticleDynamics::DebugRenderer> dbre; // debug render engine
	bool m_paused = false;

	void update() {
		re->update(tx::gm::impl::FrameworkAccessor::window(framework)->handle);
		if (m_paused) return;
		lua->runtime();
		engine->update();
	}
	void render() {
		//f32 a = 0.25656854249;
		//dbre->drawLine(vec2{ -1.0f, -1.0f }, vec2{ 1.0f, 1.0f });
		//dbre->drawLine(vec2{ -a, 0.0f }, vec2{ 0.0f, -a });
		//dbre->drawLine(vec2{ a, 0.0f }, vec2{ 0.0f, a });

		dbre->drawLine(vec2{ -1.0f, -1.0f }, vec2{ 1.0f, -1.0f });
		dbre->drawLine(vec2{ -1.0f, -1.0f }, vec2{ -1.0f, 1.0f });
		dbre->drawLine(vec2{ 1.0f, 1.0f }, vec2{ 1.0f, -1.0f });
		dbre->drawLine(vec2{ 1.0f, 1.0f }, vec2{ -1.0f, 1.0f });

		dbre->draw();
		engine->draw([this](std::span<const tx::vec2> _) { re->draw(_); });
	}
};


inline int application() {
	try {
		std::cout << "Initializing Application...\n";
		Application app;

		std::cout << "[Status]: Main Loop Starts.\n";
		app.run();
	} catch (const std::exception& e) {
		std::cerr << "[FatalError]: " << e.what() << '\n';
		return 1;
	}

	std::cout << "[Status]: Terminating...\n";
	return 0;
}