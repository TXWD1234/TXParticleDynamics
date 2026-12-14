## 2026-10-08 23:07:38:<br>Category: Development Documentation<br>Topic: Project Overview
Welcome to the development of TXParticleDynamics (TXPD), the particle physics engine targeting to reach the limit of the CPU computation.
It is designed for the absolute maximum raw CPU performance, carrying the only pursuit of simulating massive quantity of particle collisions, utilizing (one of) the fastest language known to man kind: C++, custom OpenGL rendering pipeline made from scratch, and various intrinsical optimizations, namely Parallel Processing, SoA, SIMD to achieve the absolute extremity of the hardware.
The TXParticleDynamics project is backed by [TXLib](https://github.com/TXWD1234/TXLib), a C++ general purpose library designed for performance and versatility. TXLib will handle graphics, data management, math and a variaties of infrastructures of the project, while TXParticleDynamics focus on physics logic and hyper optimization.
The target of TXParticleDynamics is to handle 1,000,000 object in 60 UPS with *20 threads running 4.7GHz along with 24GB of RAM (this is just the specification of my machine)* with merely CPU computation, without Compute Shaders.
The development of the project must be relentless, no amount of implementation difficulty can resist the pursuit of extremity.
*The only limitation, is the machine, not the software.*

## 2026-10-08 23:27:52:<br>Category: Development Documentation<br>Topic: Development Overview
### Development environment
OS: Arch Linux
Language: C++
*Managed with CMake.*
Code Editor: Visual Studio Code
Developer: [TX_Jerry](https://github.com/TXWD1234)

### Development Schedule
Given that TXLib (which is also developed and maintained by myself) is the vital dependency of the project, some infrastructure is required to be completed before the actual development of the project can begin, namely the following:
- TXData Overlay Pattern Refactor
- TXGraphics Refactor
- TXMath V2 Refactor
After above all completed, in which are targeted in early November, the development of the physics engine will begin.

## 2026-10-09 19:40:27:<br>Category: Development Documentation<br>Topic: Grid System Design
*This is just a brief explaination of the GridSystem's role. The actual logic explaination is going to be in the formal documentation instead of this random report.*
The Grid System is a vital performance optimization of the engine, serves for the broad phase filtering process, reduce the exponential time complexity growth to linear growth.
The grid system adopted by this engine is uniform grid system with some optimizations applied.
It is a giant 2D array of grid cells, each grid cell stores the IDs (ECS index) of the particles in it's range respectively.
The following described the grid update logic that is performed every iteration to update the grid system against the new object position.

---
There are 3 phases of the grid system (gs) update:
- Collect object distribution information
- Compose grid index array
- Compile final grid system array

### Variables and Settings
```cpp
N = 1000000 // object count, as well grid cell count
T = 20 // thread count
```
*Performance analyzation and notes are in italic.*

### Collection
*Parallel: true*
*SIMD: true*
Buffers:
- (Input) Position Array (`vec2[N]`)
- (Output) Object Distribution Array (`u8[T][N]`) *The capacity of `255` of `u8` still yields a ton of excess space for the purpose array. Each element is only for a single cell in a single thread, in which the theoretical maximum count of object a cell can hold is 4. DevNote: reduce to u4.*

Iterate through the Position Array and calculate the grid index.
This process is split into threads, each thread talk `1/T` of the entire Position Array, and output to their respective partition in Object Distribution Array.
The output format is: `arr[index]++` increment the counter at the respective coordinate.
*Threads are lock free since no data write overlaps; Each thread only access it's designated buffer partition, avoiding Read-For-Ownership.*

At the end of this stage, Object Distribution Array should be produced with information of the amount of object each cell contain across all threads.

### Composition
*Parallel: true*
*SIMD: partial*
Buffers:
- (Input) Object Distribution Array
- (Output) Grid Index Array (Arena: `{MasterLookupTable: u32[N], EntryList: {embeddedLookupTable: u8[T], entries: u32[<overlapping-thread-count>]}[<populated-cell-count>]}`)
- (Intermediate) Cell Population Array `u16[N/16]` *u16 because a cache line is 64 bytes, which is 16 u32 (might be adjusted later for SIMD)*

The process of composing Grid Index Array has 2 phases, namely:
- Fence Collection
- EntryList Construction
The entire purpose of Grid Index Array is to optimize for the execution speed of the third major phase: Compilation.

#### Fence Collection
Collect meta data for further lock free, relocation free EntryList Construction.
This phase determinds the location of all empty cells, as well as the write head position of each thread stride.

Threads are now splited against N associated with the Object Distribution Array, each targeting a stride of `u32` across all `T` partitions. (which means un-contiguous, multi-dimensional access) (This defines "thread partition" in this phase: the partitions of buffer that are assigned to each thread.) Now each thread partition consist all Object Distribution Information of grid cells in `1/T` of the entire grid system.
Each thread cast each u32 value into boolean value, then mask them together to create one integer bitmask expressing the population of each cell, stored in Cell Population Array.
*Cell Population Array is also partitioned, each integer element are exactly corresponding to same amount of cells, therefore no write conflict present. Reading from Object Distribution Array is completely SIMDable.*
Then each of the other `T` partitions, being processed by the same thread, is similarly masked, and combined with the previous masks via or.
This produces the final product of Cell Population Array, representing the population of all `N` grid cells.
During the above process, all values in one thread's partition are sumed, outputing in intermediate buffer `u32 objectCount[T]`, representing the count of objects in all cells of that thread partition.

At the end of the phase, all one bits in Cell Population Array are to be counted in isolation of thread partition, result in `u32 populatedGridCount[T]`, which represents the count of populated cells of each thread partition. Then it is combined with `objectCount` in formula: `populatedGridCount[i] * ceil(T/4) + objectCount[i] * 1` to create the final result of Fence Collection Stage: `u32 fenceArray[T]`, the write head index of each thread in EntryList Construction phase, in unit of u32.
*Notice that the fences produced with this formula is not certainly 100% compact, because in edge cases where two object fall in the same grid in the same thread partition, the final entry count in Grid Index Array's EntryList's entries will be less than expected (calculated by `objectCount[i]`). But since that case is relatively rare, and optimizing it would trade more valuable property than a compromise on absolute compactness, this is considered as minor and is accepted.*

#### EntryList Construction
This is the actual process of composing the Grid Index Array.

All threads now are still targeting the same thread partition from previous phase, with the additional write head `fenceArray[i]` in Grid Index Array's EntryList.
Each thread are to iterate through their assigned thread partition in Object Distribution Array in the sequence of cells (which means multi-dimensional stride access), and create a cell entry in Grid Index Array for each entry:
- Register in Grid Index Array's MasterLookupTable: `lut[gridIndex] = writeHead`
- Construct an entry in Grid Index Array's EntryList
  - collect all thread slices of the cell and increment the object counter by the value of the respective thread slice for each entry in `entries` (the expecting value is 1)
  - increment the write head
The object counter root is from a psa constructed by `objectCount`.
Use Cell Population Array to skip empty partitions. This may introduce branch, but it saves `T` access and `T` operations in the Object Distribution Array, as well as the lookup table registeration, and the cell entry that otherwise would cost more than a branch both in present and the future.*

This process creates the Grid Index Array for the third major phase: Compilation to determind the write head of any specific thread for any specific cell, thus completely avoiding relocation.
The interface for Compilation is: `gridIndexArray[gridIndex]` to get the index of the cell entry from root of the arena, use that index to find the root of the cell entry, then use the embedded lookup table to get the write head for the specific thread.
*2 indirections, all within the same buffer, the second one is almost free since the destination and the embedded lookup table is almost guaranteed to be in the same cache line.*

### Compilation
*Parallel: true*
*SIMD: true*
Buffers:
- (Input) Position Array
- (input) Grid Index Array
- (Output) Grid System Array

Similar to phase 1 Collection, threads are again splited among the Position Array, each assigned to `1/T` of the Array, and calculating the grid index of each position.
But this time, after the grid index is found, use that index along with the thread id of the thread to find the exact write head in Grid Index Array, and then write the object id to that address, and increment the write head.
*Becasue Grid Index Array is optimized for memory footprint, it can fit in L3 cache, which means a very fast lookup for this stage.*

Finally, the grid system array is now produced.

## 2026-10-10 11:12:26:<br>Category: Development Report<br>Topic: Designing Grid System
Okay so, first I must admit: the above algorithm is way too over-complicated and is fundamentally flawed.
The biggest flaw is: During the 3rd phase: Compilation, the write operation into the final Grid System Array is completely random, which means 2 threads can write to adjacent element simultaneously, which means potential false sharing cache line and thus triggering Read-For-Ownership.
Another flaw is the memory footprint of the Object Distribution Array is too big to endure. As the example of `N = 1,000,000` and `T = 20`, it is a whole 20MB buffer need to fit in the cache line, combined with every other buffers, they are a little excessive even for the L3 cache of the most powerful machines.
The unfortunate thing is, I realized that when I almost done writing the documentation, and at that point it is going to excruciating for me to not complete the documentation, so the flawed algorithm eventually lasted.

Apart from the flawed result, I actually think the design of the algorithm is pretty elegent. The core part of my optimization was phase 2: Composition, with the target of reducing the memory footprint of the Grid Index Array from the naive `u32[T][N]` to something smaller. And I'm proud to say that this specific target was achieved flawlessly. It is just I am not wise and sensitive enough to identify the real flaw of the entire algorithm.

Finally, I want to conclude this report with the lesson I've learned: always examine the algorithm thoroughly before putting real effort to it.
But to be fair, it is actually not too late, since I made the incredible correct decision of writing the documentation first before actually implementing the algorithm, which takes much more effort.
*Another lesson is to tell myself to stop when I feel like the algorithm is getting way too complex.*

## 2026-10-11 16:31:56:<br>Category: Development Report<br>Topic: TXLib: TXData: Overlay Pattern: Refinement to previous architecture and Bug fixes
- Add OverlayBaseIntrinsicsAccessor to grant OverlayAlias access to intrinsics of any OverlayBase
- Add Reallocation Policy to buffer_trait for OverlayBufferExpansionResize and OverlayMMW's copy semantics to respect custom constraint of buffer, such as pow2
- Fix OverlayMMW passing `TArgs` entirely into Overlay without taking out the allocator arguemnt at the end
- Fix `s.self()` ambiguity in CRTP interface helpers's deducting this functions
- Unify Allocator representation across components: store as value, copy when rebind, reference whenever possible
- Flatten the `overlaySetBufferState` call in `OverlayMMW::copyReallocate_impl` to fix size value stale bug
- Various of other small bug fixes

## 2026-10-11 21:32:37:<br>Category: Development Report<br>Topic: Implement Draw Circle
*It's been a while since the last time I did anything regarding rendering, so there are a lot things I need to pick up.*
The logic of drawing circle with GPU is quite elegant. You act like you are drawing a square, passing teh ordinary 4 vertices to the vertex shader (which process every single vertex of the mesh) as usual. This made the API for draw normal sprites and circles uniform. And then in the fragment shader (which process every single pixel in the range of the vertices), you calculate the distance between that pixel and the center of the circle, scale the alpha value with the distance where (conceptually) any pixel that has distance bigger then the radius become transparent.
*I was really trying to explain...*
The shaders are the essence of this entire logic. And that's exactly what was implemented in this report.

## 2026-10-11 21:40:38:<br>Category: Development Report<br>Topic: Implement Basic Solver
*Because the "MVP" requirement to submit, this task was pulled from the schedule and granted maximum priority...*
This is the humble beginning of the master piece.
The Basic components are implemented, including:
- Verlet Solver
- Gravity Solver
- Collision Solver
And foundational components such as SoA data structure and Engine Interface are all introduced.
Suffices to say that, this is a functional Particle Physics Engine already.

*It is actually very incredible I can complete this in this few hours. I was expecting a much harder route getting here, given that the first time me making the physics engine took me an entire month to figure out the logic.*
*But it's actually pretty reasonable. I am building this standing on top of the sholder of a giant. Obviously that giant is me, of course.*

### Testing Result
Substep 8:
- 500 object
- 90 average FPS

Substep 1:
- 1500 object
- 120 average FPS

## 2026-10-11 22:52:02:<br>Category: Development Report<br>Topic: Drastical Performance Increase
*Uhhh so I just found out that this entire time I've been benchmarking the program was compiled in debug mode.*
In release build, the performance profile was shocking:

Substep 1:
- 7500 object
- 200 average FPS

## 2026-10-15 17:14:49:<br>Category: Research Report<br>Topic: Using `sol2` to Integrate Lua
For performance's sake, a proper engine is almost always written in a compiling language, such as C/C++.
But the trade off of compiling language is the lack of dynamic testing capability and protability. And that's the entire reason for scripting language to exist.
Integrating with a scriping language, means that the engine expose a set of API in that language, and grant the script capability of altering the engine's behavior.

It allows external, non-compiling scripts being able to program custom logic with the engine, without re-compiling the entire engine.
Which means now once the engine is stable, programmer can use scripting language to utilize the engine, without modifying the source code and recompile the entire thing.

---
Lua is is choosen scripting language of the TXParticleDynamics because how well it could integrate with C++ and how clean it's syntax is. Also for it's absolute performance advantage among other scripting languages.
*The Lua here is refering to standard Lua, excluding LuaJIT or Luau. It is a weighted decision to omit LuaJIT, because it lacks support of modern lua, and it's performance optimization is negligible in the usage of the engine, in which the lua script never perform heavy computation.*

---
*The raw C API of lua is very convoluted to use, therefore a wrapper library in this stage is absolutely necessary.*
`sol2` is the most mature library in the community, heavily utilizing template meta programming to reduce runtime overhead. It is almost the physical limit of the speed for cross boundary lua <-> C++ communication.

### CMake Setup
*Although sol2 is header only and theoretically be used with only one header, proper CMake setup is still strongly encouraged.*
First, clone the [offical repository](https://github.com/ThePhD/sol2).
In CMakeLists.txt:
```cmake
find_package(Lua 5.4 EXACT REQUIRED)
add_subdirectory(${CMAKE_SOURCE_DIR}/libs/sol2)

# add_executable / add_library

target_include_directories(<your-project-name> PRIVATE
	${LUA_INCLUDE_DIR}
)
target_link_libraries(<your-project-name> PRIVATE
	${LUA_LIBRARIES}
	sol2::sol2
)
```
*The `find_package(Lua 5.4 EXACT REQUIRED)` was to resist any newer Lua version that sol2 doesn't support.*
*`<your-project-name>` is the target identifier of the project.*

### Exposing Interface
#### Basic sol2 API
The generic inclusion of sol2 resembles the following:
```cpp
#define SOL_ALL_SAFETIES_ON 1
#include "sol/sol.hpp"
```

To begin, a `sol::state` object must be created. A `sol::state` object represents a running Lua virtual machine. All operations of sol2 involves this state object.
```cpp
sol::state lua;
lua.open_libraries(sol::lib::base, sol::lib::math, sol::lib::string); // setup the lua standard library is also necessary
```

To set value of a variable or create a variable:
```cpp
lua["variableName"] = <variable-value>
```
This semantic supports a various of types, in which they will be automatically converted to it's corresponding lua type.
It supports all primitive built-in types, strings, pointers, and functions.
sol2 also provides method for user to define their own types and how those types can be accessed, via `lua.new_usertype`:
```cpp
m_impl->lua.new_usertype<tx::ParticleDynamics::EngineParameters>(
    "EngineParameter",
    "MaxEntityCount", &tx::ParticleDynamics::EngineParameters::MaxEntityCount,
    "SubstepCount", &tx::ParticleDynamics::EngineParameters::SubstepCount)
```

To expose a function, it is exactly the same as if trying to set a variable. Every function can be interpreted as a functor:
```cpp
lua["functionName"] = [](){}; // lambda (recommanded)
lua["functionName"] = std::function<void()>{}; // std::function
lua["functionName"] = &func; // function pointer
```

To bind a lua variable with a reference of a C++ variable, use `std::ref`:
```cpp
lua["ref"] = std::ref(v);
```
This create a "persistent mapping" of that variable in lua, in which it operates exactly like reference in C++, when it's edited on one side it is immediately visible on the other side.

To read a variable, use implicit conversion or use explicit `.get()` function:
```cpp
int v = lua["variableName"];
lua["variableName"].get<int>();
```

To null a variable (set it's value to `nil` and remove it from it's scope):
```cpp
lua["variableName"] = sol::lua_nil;
```

#### Organizing Interface with Table
There's no native namespace in Lua. Organizing free functions and globals in a table is the standard practice.
The syntax of accessing a table is exactly the same as accessing the global state. *It because the entire Lua global scope is intrinsically a giant hash table, no difference then a Lua table instance.*
To create a table:
```cpp
lua["tableName"] = lua.create_table("tableName")
lua.create_named_table("tableName")
```

### Creating API Definition for Linters
Because Lua is dynamically typed, there's no way for the linter to know the API you ingected, therefore you need to explicitly provide it in a separate file.
This file is a "definition file", it don't perform any actual operations, it is only a hint for the linter to know what field are there.
*This is called LuaCATS (Lua Comments And Type System).*
```lua
---@meta
-- The ---@meta declares that this file is a definition file

-- define a class type
---@class MyClass
---@field value number
---@field func fun(val: number)

-- define an instance
---@type MyClass
obj = {}
```

### Executing Lua Script
To directly execute a lua script:
```cpp
lua.script("<script>")
lua.script_file(<file-path>)
```

But notice that calling script function requires the lua parser to parse it into byte code everytime. For scripts being frequently called, explicitly compile the script once and cache the byte code is vastly superior.
```cpp
sol::load_result res = lua.load("script");
sol::protected_function script;

if (!result.valid()) {
	// Error
} else {
	script = res;
}

script();
```

### Compilation Time Concern
The sol2 library is header only and heavily utilize template meta programming, resulting noticable compilation overhead if included naively.
To reduce compilation overhead, sol2 should never be included in a header and propagate to the entire codebase.
Limit sol2 inclusion in cpp files, along with the Pimpl Pattern is the standard practice of sol2 inclusion.

## 2026-10-15 17:16:34:<br>Category: Personal Journal<br>Topic: How I've decided to finally integrate scripting language
For quite a long time, all the way back to my first physics engine, I always desire some kind of external configuration for my engine that can change it's behavior, so I don't need to compile the entire thing everything I want to test features. I always like to tweak numbers over and over again just to see how things interact under different circumstances, and the rate of me doing it is so frequent that the few seconds of C++ compilation is unbearable.
At first I made a Json library, hoping I could put my configuration there and only modify that. It did work, but only for a small portion of the demand. The core problem was Json is limited to static values and cannot express logic, thereby forcing me back to C++ when I want to create different demos.
And I understood that a Turing Complete language is absolutely necessary to accomplish what I am targeting, so for a long time I was theorycrafting my own scripting language *(What? You think I'm going to trust a random language that I never knew before? What if it's slow? What if it's as horrible as Python?)*, in which I eventually made (Yes I am talking about [TXCSL](https://github.com/TXWD1234/TXCompute/tree/main/Software/components/TXCSL)) and quickly threw away, because I've realized how convoluted making a interpreter is, and how hard it is to make it ***FAST***.
And eventually I discovered Lua. I noticed it when [hyprland](https://github.com/hyprwm/hyprland) decided to do a massive overhaul of the API and completely switch to Lua for configuration, and I had to desperately watch my Arch installation crashing over and over, while I am urgently having a project to finish, thus miserably forced to use Windows for a few weeks and finished the project, only to come back hopelessly look at the Lua API like it's some kind of alien gibberish.
*Okay that was over exaggerating, but you get the idea.*
The time I acknowledge it and really started consider integrating with it was when I noticed that Factorio, the one most performance minded and heavily optimized game I known of all time heavily relies on Lua scripting for all it's content. I was like: "Factorio is trying to be very fast and is indeed very fast, and it uses Lua, so I probably should as well."
Upon further investigation, I realized that the deal Lua had offered was much better then what I thought. The fact that it is designed to be integrated with C/C++ from the beginning made me really set a preference on the language.
So while already looking forward to integrating with Lua, I started this TXParticleDynamics project. I immediately identified the demand of a scripting API when I first completed the engine prototype, and decided this would be the best opportunity to integrate it, in which I did.
Unsurprisingly, Lua had delivered even more surprise the moment I actually get into it. The simplicity and minimalism pursuit of the syntax is one thing that really triggers me; How clean and straight forward using sol2 library to integrate with it is another thing. Also I just love that it produced almost negligible performance overhead despite running 60 times a second.
And yeah, that's my story with Lua, thank you for reading I guess. *This report was started to be a technical progress report of the recent few days, but I've realized it's getting too personal and geniously change the category to personal journal.*

## 2026-10-16 17:45:39:<br>Category: Development Report<br>Topic: Lua Integration and numerous Post Prototype Refinement
*Maybe rather then celebrating when a project reaches a major milestone, I should start crying instead. Because I know the following days would be bloated with extremely boring refinement and stress testing. Or maybe I really should celebrate, because I know that those seemingly trivial refinements are practically the most important development stage of the project, and is what actually makes a project from a prototype to a product.*

After the legendary burst of production, which had established the foundation of TXParticleDynamics: The collision solver, what was immediately followed was maintenance issues and accessibility integrations.
The most major progress made during this update was the introduction of **Lua Integration**. The integration provides a set of APIs exposed to the lua scritping environment and can be called from a script to interfere engine behavior.
During this update, the substep logic was corrected and delta time integration was adjusted to correct state.
Some other moderate or minor changes made during this update:
- Added isometric rendering option
- Added numerous feature interfaces including `applyImpulse`, `applyRotationalForce`, etc.
- Numerous demos in was implemented in form of Lua script packs

## 2026-10-18 12:11:26:<br>Category: Development Report<br>Topic: Infrastructure: Concurrency
Concurrency is one of the most important planned optimization for the engine. Multi-thread execution divides update time almost linearly with the thread count and made exploiting 100% of the CPU's power possible.
In this update, the infrasturcture of concurrency was implemented.
Introducing `TaskThread`, a single thread manager capable of storing assigned tasks and execute them sequencially.
It can accept multiple task functions, although the parameter must be identical, it can be overcomed by making the parameter a union or `std::variant`, or reusing fields of a struct.
It is optimized for performance, *because of course it is,* using no locks but purely atomic operations.

## 2026-10-18 15:55:52:<br>Category: Development Report<br>Topic: TXLib: TXMath: Geometry Refactor
Moving on to proper geometry integration such as Grid System, the project cannot continue to rely on the ancient TXMath from a year ago. Several flaws founded before, along with the inefficiency and inperfection of the entire architecture had driven this refactor, and now it is finally the time to do it.
In this refactor, the entire `vec2` / `Coord` implementation was refactored to the templated `Vec<D, T>` version, the `geom_utils.hpp` utilities are also refactored for correctness and consistency.

## 2026-10-18 15:58:42:<br>Category: Development Documentation<br>Topic: Grid System Overview
The objective of week 1 (next week) is to implement the Grid System Optimization.
Grid System Optimization turns the update time scaling from exponential to almost linear, which drastically decreases the total update time.
It works by dividing the entire simulation world space into small uniform sized grids. Then during collision update, the objects in each grid would only need to compare against the objects in the surrounding grids, instead of every other object in the entire simulation world.

### Constructing and Updating the Grid System Array
The Grid System Array (gsArray) an array storing IDs of objects in each grid. The gsArray is arranged in the form of PackedPartedArray, mapped by Grid System Index Array (gsIndexArray).

#### Construct the GSArray
The construction of the GSArray utilizes algorithm of Radix Sort paired with Counting Algorithm.
There are 4 stages of the construction of the array, listed as following:
- Find grid pos of each object (gridpos array)
- Construct gsIndexArray
  Independent from the following stages, the construction of gsIndexArray first need to read the gridpos array and count the occurance of each grid index in another N array, and the turn that array into a PSA array as the final index array. In which the first step can only be done in a single thread.
- Primary sort
  Sorting gridpos (Lower 10 bit) into primary bucket array, which stores the upper 10 bits of the gridpos.
  Along with that, an index array aligned with the buckets is also constructed, holding information of the object ID of each corresponding gridpos in the primary bucket array.
- Secondary sort
  Using primary bucket array, the secondary sort create the final GSArray by sorting each element in the primary bucket array, and instead of putting the gridpos value to the destination bucket slot, the corresponding object ID of that element is placed in the slot.

#### Update the GSArray
Updating the array is just reconstructing the array, since given that the position distribution of the objects are complete unpredictable with actual calculation, any extra branching or policy to attempt reuse the previous gsArray is completely extra overhead.

## 2026-10-19 10:19:37:<br>Category: Development Documentation<br>Topic: Grid System Infrastructure
- TaskThread for multi-threading
  - SPSCQueue
- ZGrid
- PackedPartedView

## 2026-10-19 23:02:23:<br>Category: Development Report<br>Topic: Completion of the Preparation of Grid System
As stated above, the design of the grid system is now settled.
And all infrastructures of grid system are also implemented.
A week after finishing the basic solver, it is finally time to embark our optmization journey.
At this time, the implementation of Grid System has began.

## 2026-10-23 00:56:41:<br>Category: Development Documentation<br>Topic: Update on Grid System Design
Originally, the Grid System produces a grid system array and it's corresponding mapping array. And then intended for the future collision update to use that array to indirectly access the object position array in grid order.
But it turns out that the memory footprint of the Grid System Array, as well as the indirection overhead can be completely eliminated: Instead of storing an indirection method, sort the position buffer directly during secondary sorting - the final step which originally produces the grid system array.
Though, every single SoA buffer parallel to the position buffer are also required to be sorted correspondingly, or else the indirection is introduced again.
But then if the user of the engine has an external SoA array mapped to the object IDs, for instance, a color array, the internal sorter won't be able to sort them.
The appeared optimal solution was a hybrid design: sort all the internal arrays in parallel, and also keep an indirection table of the object ID exposed outside of the engine to the internal index in the parallel buffers.

## 2026-10-23 01:04:40:<br>Category: Development Report<br>Topic: Implementing Grid System
As the most un-productive part of the week advances (the weekdays), the Grid System implementation slowly progresses.
Due to the massive amount of infrastructure required for Grid System, as it's the first serious component of the Engine up to this point, the actual progress of the Grid System was significantly delayed.
The major bottleneck was Concurrency infrastructure. I haven't had any serious attempt for multi-threaded projects since TXLib started, therefore there were a lack of utility in TXLib regarding concurrency. That means everything must be implemented from scratch, and due to my lack of knowledge at the field of concurrency, the process was not considered efficient.
However, the hardest part are already resolved. The necessary infrastructures are now all completed, and finally the actual implementation of Grid System can begin.
*Didn't I said this already?*
Currently, the first stage of the construction of Grid System was completed, as well as the counting of the primary sorting.

## 2026-10-23 01:12:49:<br>Category: Development Report<br>Topic: Fixing Compatibility Issues
After received the review from the prep week 2, I've realized several fatal flaws in my build from source system. Some major ones are namely:
- TXLib reference was only on TXLib main branch, which was stalled since I started the massive refactor and ended up working on that branch for half a year. Fix: Changed to target branch refactor/lib-structure.
- sol2 was managed by git submodule, which requires explicit flag to auto fetch the repo, which is not ideal for my targeted staight-forward building, since it's impossible to set it as default and I can only document it *(, and apparently not everyone reads documentation)*. Fix: Switched to the TXLib style dependency management: LOCAL_DIR exclusively for my own machine's development, and cmake FetchContent for any remote clones
- Benchmark data and guide was incomplete. Reviewer was complaining about not getting the performance promised. Since there were several subtle detailed must be documented explicitly and won't be considered otherwise, adding it to the README is completely necessary.

## 2026-10-23 23:00:59:<br>Category: Development Report<br>Topic: Completion of Grid System Primary Implementation
Surprisingly, the implementation phase finished rather quickly. It's almost like I announced the beginning of the implementation yesterday. *It's actually not even 24 hours prior from now...*
During implementation, several design changes were made. Detailed documentation for the final design architecture is schedule to be written later, once the final completeion of Grid System had arrived (after all bug fixes and benchmark), so here's a brief overview:
- Grid Index Array is constructed directly from secondary sort.
- \[P01\]: Instead of constructing a grid system array to access the position buffer indirectly in the future, rearrange the position array directly during secondary sort to match the grid system layout. Effectively sorting the position buffer. This way the extra memory footprint of the grid system array is now reduced, as well as the indirection overhead for future access.
- Added a single threaded pre-process (`constructSecondarySortMeta_impl`) prior to Secondary Sort to calculate all meta data required for Secondary Sort Counting (`constructSecondarySortBucketIndex_impl`)
At this point, although the general logic of Grid System was completed, there are still several following tasks to be completed:
- Fix buffer size / capacity mismatch bug (potential refactor from `std::vector` to `tx::BasicStorage`)
- Handle Out-of-Bound object edge case - When objects are out of the `[-1, 1)` range
- Integrate with the engine
  - Implement grid based collision handling loop

## 2026-10-25 12:09:50:<br>Category: Research Report<br>Topic: Solving the object member initialization problem with `std::optional`
Thoughout my development of engines and libraries in C++, a long standing problem always bothers me.
Imagine having an instance of a object (Engine) which requires a very complicated logic to make it's constructor arguments, and it is to be stored as the member of another object (Parent). The problem is, that complicated logic must be excuted in a function, and if you put it in the constructor body of Parent, the Engine object was previously default constructed.
There are several methods I've tried to solve this, namely:
- Provide default construction and move semantics in Engine, and move assign the default initialized Engine instance. *Flaw: if engine haas any self reference or pointers created during it's construction, those pointers become dangling after move.*
- Provide default construction and explicit `init()` function to initialize. *Flaw: ahrd to maintain, redundent syntax and don't work for any dependency that does not follow this exact same pattern (the pattern must propagate both downstream and upstream)*
- Use `std::unqiue_ptr` to store the Engine. *Flaw: Indirection overhead and WHY DO YOU EVEN USE A POINTER????*
- Do everything in initializer list by using lambda or static method to contain the logic. *Flaw: Access of a static function is relatively limited and it also mess up initializing order. Also it don't work in cases where there are too many members, because then the syntax bloat will become unbearable.*

Eventually, after all that suffering and searching in darkness, I've found the perfect saving grace C++ offers: **`std::optional`**
It's very similar to the `std::unique_ptr` method, but instead of a heap allocation, `std::optional` holds a local, inlined buffer of `std::byte[sizeof(T)]`, and thus achieving `std::unique_ptr`'s almost perfect initialization defering interface with zero overhead.
```cpp
class Engine {
	Engine(...) {}
	// move_copy_semantics deleted
};

class Parent {
public:
	Parent() {
		// complicated logic
		engine.emplace(...);
	}
private:
	std::optional<Engine> engine;
};
```

## 2026-10-25 15:37:00:<br>Category: Development Report<br>Topic: Debugging GridSystem
*Ah~ The joy of debugging...*
*So many bugs, there are so many bugs...*
After several iterations of AI review, most major bugs were caught before runtime test, but there are still several major bugs remain, including:
- Primary Sort source index offset mismatch
- Secondary Sort index increment
- Secondart Sort traversal order mismatch
While trying to debug, a new suite of debugging tool was created in debug.hpp.
*The process was too painful I already forgot what was it exactly and could even write proper report..*
Eventually, the test was passed, and that marks the validation, of the Grid System implementation.

## 2026-10-25 23:09:45:<br>Category: Development Report<br>Topic: Integrating GridSystem
*Originally I feel like there are almost nothing to talk about here, but I guess the important thing is that this entry is present here as a milestone...*
Once GridSystem is logically complete, the next target is to actually use it in the collision solving and thus boost performance.
The grid wise update logic was mostly inherited from the last physics engine I've made, including the halved access range of each grid instead of the full 8 neighbors to prevent updating twice, and the discriminated traversing against edge cells which don't access a complete range of neighbours.
What was new was instead of branching, compile time dispatch was used, thereby benefiting performance.
However, the collision update is not at it's final form. The present version is simply a working bridge, not the extreme algorithm this project is pursuing.

## 2026-10-25 23:16:56:<br>Category: Development Report<br>Topic: Refactoring physics solvers
*After many fiddling, I've got myself a very broken engine. And at last, blested by the power of some unknown intelligence named claude, the solver was rectified.*
After the grid system integration first completed, the test was almost disappointing. With substep 1, as few as 1000 objects are enough to create pressure explosions.
*If you are not familiar with the physics engine lingo, pressure explosion is basically when a ton of objects was pushed in a small area by some force, and the solver is somewhere flawed and introduced energy, which created a feed back loop of accumulating energy, and evetually propagated all that energy to the surrounding objects, creating an accleration so powerful that the entire cluster was affected and flew outwards.*
I was panicing at the start, thinking that it's because there are somewhere wrong in the grid wise collision update. But after searching and comparing with the older engine instances, I've confirmed that the instability was present in the engine this entire time since the first day the solver was written.
And after I started the process of attempting to rectify the problem, even more problem showed up. And eventually I lost my sanity and started tweaking numbers and formulas around, concurrently desperately screaming at my LLM.
At last, after I've realized I had stuck in a deadlocking loop, I decided to break out by swtiching to a new context and appeal assistence from the unknown intelligence named claude.
After minutes of diagnosting, a confirming proposal was made, and surprisingly, it worked.
*Idk why I decided to express the whole thing like that.*
So yeah, it's again the power of AI. But still, I consider this a victory, because what I am really after is not the physics, but the performance optimization.

## 2026-10-29 12:08:05:<br>Category: Development Report<br>Topic: Fix Clangd Header Problem
As explained before (Clangd Header Parsing Problem and Solution), clangd had some problem when editing header files. It does not read compile_command.json well and therefore not cooperating with CMake, causing all the inter-library inclusion to fail.
The solution from last time, however, was flawed when developing out side of TXLib directory. Since anything outside of TXLib directory cannot access the .clangd file inside of TXLib directory.
*There were also some desperate AI fiddling last time, and I was almost ignorant against clangd's logic and didn't bother learning it, but this time the solution was the logical conclusion after I've studied clangd's architecture. All of that are essentially saying: "The old solution was flawed, the new one is flawless."*

## New Problem
The principle is:
**For a header file to be correctly parsed, 2 condition must be satisfied: It must be able to find the compilation database (`compile_command.json`) and in that database it was compiled against, that header must be included by some cpp file.**

It has been proven that header files **can** read compile_command.json, but only when it is included by a cpp file (an actual transition unit).
So now the problem becomes, once the programmer (me) had ensured the header file is included in some cpp, how can clangd figure out where the compilation database is?
The method to set the compilation database path is:
```yaml
CompileFlags:
  CompilationDatabase: /path/to/database
```
In the old scenario of TXLib development, this is obviously very easy, it's just a relative path within the directory.
But now the problem is, when there's a project external to TXLib, who is referencing TXLib locally (`tx_add_txlib(LOCAL_DIR ...)`), that project might also modify TXLib source code. But once the source code is modified, the old compilation database of TXLib in TXLib's directory is stalled. And since there's no way for the .clangd in TXLib to know where that external project is, it is impossible for TXLib to use the new database compiled by the external project.

## First Solution
Since clangd lookup .clangd only towards outside of the directory, if TXLib is somehow inside the directory of the project, then it should find the .clangd at the root of the project, which knows where the compilation database of that project is, and thereby achieving the objective.
But copying the entire TXLib to a project means editing it don't sync to others, even with github managing it, the push and pull is going to be crazy, and that's no good.
Fortunately, there's this symlink thing exists, that acts as a reference to something on the disk, and can be accessed directly as if it is just a copy of it, but auto sync at the same time.
And that's exactly what we need. By symlinking the entire TXLib directory into the project and referening that, all files path are now literally inside project folder, and then clangd lookup will find the .clangd from the project root, which defines the compilation database as the newest project compilation database.

## Final Solution
However, the apparent perfect solution appeared to be flawed. The reason is that clangd resolves symlink path to real path internally undoubtedly, and no configuration can change it. That means even in VSCode file explorer I can open a file in TXLib and have clangd parse it with no problem, when VSCode tries to ask for a path from clangd, for example the F12 Go to Reference feature, the file opened has the real path in TXLib returned by clangd, which fails to parse.

To solve that, I finally gave up trying to fight against clangd and instead obey it's rules.
Since clangd start .clangd lookup from the opened source file, to be *clangd compliant (I am speaking very sarcastically right now. If you cannot tell, I HATE this.)*, the .clangd file must be in TXLib directory.
And building around that invariant, another invariant can be deduced: The `compile_command.json` must be globally static, which means it must be always at a fixed path in the file system.
And that drived the final design: Everytime a project referencing TXLib builds, it copys the `compile_command.json` the compilation produces to TXLib's compilation database path, and overwrite anything that was there before, which is persumably previous compilation database.
Copy here is chosen instead of symlink is because when a build in TXLib edited the `compile_command.json` in TXLib, in the case of symklink, it's going to sync to whatever project last linked their `compile_command.json` to there, which is going to mess up that project's clangd because TXLib doesn't have the entities specific to that project, While copy is strictly unidirectional from external project to TXLib.

After the design is confirmed, implementing it is still painful. I want to restrict the integration of this out of CMake, since it's only for me, and I don't want my CMake Build System contaminated.
At first I tried to do it with `tasks.json`, but realized how hard it is to express logic in json, and quickly scrapted that idea.
And then I am suddenly strucked by inspiration: Why can't I made a vscode extension to do that?
So that's what I ended up deciding to do.
And I also decided to take this seriously, and actually organize code, care about readability and expandability, and more importantly, take this into consideration of one of my work, instead of some random utility pieced together temporarily in desperation of getting something to work.
That means, [github repoooooooo](https://github.com/TXWD1234/txlib-dev-utils) *(idk why I'm so informal... this should be serious...)*.
Speaking of which, me personally actually never utilized the language TypeScript in any of my previous projects; I was therefore simultaneously learning a new language while programming the extension utility. *(Since last sentence was so informal, I've intentionally made the following sentence exceptionally sophisticated)*
*Although I could do it with `task.json`, I've decided to write an extension anyways. Although I could let AI write the whole thing, I've decided to write it myself anyways. YEAH, I'm just like that.*
But the lesson I learned from this is that, writing "robust" and error handled application is very, very tedious and painful. And since there are no exceptionally complicated logic, AI is perfectly suitable for this job.
*Maybe next time I'll just don't care and make AI write it for me?*

## 2026-10-30 00:54:31:<br>Category: Personal Journal<br>Topic: Recovering Permanently Deleted Files (With PhotoRec)
*The simplified story was: By some unforgivable mistake, I nuked my entire `~/Programming/dev` directory.*

## Immediate Reaction
Immediately after the deletion action was performed or realized, cease any possible action that might perform write operation to the disk, as which risk the potential of overwriting the freed disk space from the deletion, hence overwriting the previous data there and thus causing true permanent data loss.
After which, check if there are any process still opening the file. If so, any of them could be immediately recovered.
If not, the most important thing following is to reboot into usb, in pursuit of avoiding any possible disk writes.

## In the usb
The objective in the usb is to image the entire partition where permanent deletion happened, therefore preventing any future writes overwriting the deleted data, and acquiring viability of the machine as soon as possible.
Here's the procedure of imaging:
1. Mount a separate partition on the disk, or a different disk. Make sure it not being the original partition, also verify that the avialable capacity is bigger then the original partition.
2. Commence the process of imaging via: *adjust the paths accordingly*
```bash
sudo ddrescue -n /dev/nvme0n1p7 /mnt/disk/arch-root.img /mnt/disk/arch-root.map
```
After the process is finished, verify the validity of the image via:
```bash
sudo ddrescuelog -t /mnt/disk/arch-root.map
```

## Recovering the data
*After several attempts in different tools, I found PhotoRec to be the most effective tool of this job. Other tools I've tried include: ext4magic.*
PhotoRec works by reading all the data in the image, and recognizing specific patterns to determind files. It does not relies on file system journals or meta data, instead entirely operating on raw data.

Launch PhotoRec via:
```bash
sudo photorec /mnt/disk/arch-root.img
```
In the tui, select the options as required. When promptedd to select scan area, choose Free for unallocated areas.
After the process has returned, a set of files should be produced at the selected destination, with some meta data header in each file. The header can be used to determind the original metadata of the file.

A custom made automation tool may be utilized to parse the result of PhotoRec:
```cpp
#include <iostream>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

//template class tx::impl::OverlayMMW<tx::impl::RingBufferOverlayBase, int>;

namespace tx {
std::string readWholeFileText(const std::filesystem::path& filePath) {
	if (!fs::exists(filePath)) throw std::runtime_error("tx::readWholeFileBin(): file path don't exist.");
	size_t fileSize = std::filesystem::file_size(filePath);

	std::string buffer(fileSize, '\0');
	std::ifstream ifs(filePath, std::ios::binary);
	if (!ifs) { throw std::runtime_error("tx::readWholeFileText(): Failed to open file"); }
	ifs.read(buffer.data(), fileSize);
	if (static_cast<size_t>(ifs.gcount()) != fileSize) { throw std::runtime_error("tx::readWholeFileText(): Failed to read entire file. Buffer size not matching file size."); }
	return buffer;
}


using u64 = uint64_t;
using u32 = uint32_t;
using u16 = uint16_t;
using u8 = uint8_t;
using i64 = int64_t;
using i32 = int32_t;
using i16 = int16_t;
using i8 = int8_t;
using f32 = float;
using f64 = double;
} // namespace tx

struct File {
	std::string path;
	tx::u64 timestamp = 0;
};

std::size_t count_files_recursive(const fs::path& dir_path) {
	if (!fs::exists(dir_path) || !fs::is_directory(dir_path)) {
		std::cerr << "Provided path is not a valid directory.\n";
		return 0;
	}

	std::size_t file_count = 0;

	// Skip permission errors instead of throwing exceptions
	auto options = fs::directory_options::skip_permission_denied;
	std::error_code ec;

	for (fs::recursive_directory_iterator it(dir_path, options, ec), end; it != end; it.increment(ec)) {
		if (ec) {
			std::cerr << "Error accessing path: " << ec.message() << '\n';
			continue;
		}

		// is_regular_file returns true for standard files (excludes subdirectories, symlinks, sockets, etc.)
		if (it->is_regular_file(ec)) {
			++file_count;
		}
	}

	return file_count;
}


int main() {

	std::unordered_map<std::string, File> data;

	tx::u32 fileCount = count_files_recursive("/mnt/usb"), fileCounter = 0;
	for (auto recup : fs::directory_iterator("/mnt/usb")) {
		std::string idk = recup.path().string().substr(0, 15);
		if (!(idk == "/mnt/usb/recup_" && recup.is_directory())) continue;
		for (auto file : fs::directory_iterator(recup)) {
			std::cout << "\033[2K\r" << fileCounter++ << '/' << fileCount << std::flush;

			std::ifstream ifs(file.path());
			char header[39];
			header[38] = '\0';
			ifs.read(header, 38);
			if (std::string_view(header) != "file:///home/TX_Jerry/Programming/dev/") continue;

			std::string vpath;
			tx::u64 timestamp;

			char meta[256];
			ifs.read(meta, 256);
			int cursor = 0;
			while (meta[cursor] != '{') {
				vpath.push_back(meta[cursor++]);
			}
			vpath.pop_back();
			cursor += 9;
			std::from_chars(meta + cursor, meta + 256, timestamp);

			auto it = data.find(vpath);
			if (it != data.end()) {
				if (it->second.timestamp < timestamp) {
					it->second.path = file.path();
					it->second.timestamp = timestamp;
				}
			} else {
				data.insert({ vpath, File{ file.path(), timestamp } });
			}
		}
	}

	for (auto& p : data) {
		std::string raw = tx::readWholeFileText(p.second.path);
		std::string_view str(raw.begin() + raw.find('\n') + 1, raw.end());

		fs::path path = fs::path("/home/TX_Jerry/temp/dev-dir-recovery") / p.first;
		fs::create_directories(path.parent_path());
		std::ofstream ofs(path);
		ofs.write(str.data(), str.size());
		ofs.close();
	}


	return 0;
}
```

## 2026-10-30 00:50:58:<br>Category: Development Report<br>Topic: TXGraphics Refactor Overview
The main objective of this week was targeted to be graphics overhaul, including refactorization of TXLib's TXGraphics infrastructure, and adding features such as camera and window resizing, *as requested by the reviewer from prep week 3*.
However, the progress of the objective was severely delayed by the process of fixing clangd header parsing issue, and the "Nuked the entire project directory" incident.
Until now, shall I finally embark on the quest of digging into TXGraphics after approximately 6 months, and attempt to refactor the entire thing to the new standard and demand of TXLib.

## 2026-10-31 05:04:43:<br>Category: Development Report<br>Topic: TXGraphics Refactor: Shaders
Upon further investigation of OpenGL shader system, a realization of the terribleness of which had manifest.
*Basically, I hate it.*
Most of my previous abstractions, including ShaderPipeline and ShaderManager was proven flawed under the general OpenGL architecture, therefore I decided to just sunset both of them
Now the new workflow is simply use the utility wrapper to create monolithic shader programs and use that directly.

## 2026-11-01 22:42:18:<br>Category: Development Report<br>Topic: Uniform
*I was expecting the uniform to be much harder, but apparently it was as simple as calling RingBufferObject's API. However, stupid me still couldn't do it faster then what I expected.*
Uniform (and SSBO) had always been a missing piece of TXGraphics. Back when TXGraphics was first implemented, uniform was still an unfamiliar concept for me, and since I didn't had any usage of it, I thereby didn't even bother learning it.
But now, as demanded by the reviewer (window resizing), camera system is necessary, therefore made Uniforms necessary.
Implementation of Uniform is rather simple, but what I document for future maintainer *(probably just me)* is: Uniform objects requires certain alignments; Construct the uniform object according to OpenGL official documentation.

## 2026-11-01 22:42:06:<br>Category: Development Report<br>Topic: TXParticleDynamics Graphics Refactor Retrospective
*This refactor was originally scheduled after the optimizations, but since the reviewer had requested it, it's priority was raised.*
In this Graphics Refactor, the graphical manifest of the Engine demo, as well as the underlying graphics library (TXGrpahics) were thoroughly refactored.

### TXGraphics
- Refactor all buffers
- Refactor Shader Management
- Add Uniform
- Add SSBO
- Deprecate ShaderPipeline
- Deprecate ShaderManager
- Add The Simple Pipeline

### TXParticleDynamics
- Add Camera System
  - Support navigation
  - Support zoom in / out
  - Support window resize
- Renderer Refactor
  - Remove redundent copies
    - Significantly reduce rendering overhead

## 2026-11-28 12:29:44:<br>Category: Research Report<br>Topic: Physics Solver Investigation
### Removal of relative velocity threshold 
```
// if (nRelVel >= -0.0001f) return;
```
Reduced visible jittering, however it is only external surpression, upon closer inspection smaller jittering are still present.

### Semi-implicit Euler & Jacobi
In a desperate attempt, I thought the reason of the feedback loop was sequencial update, and the later corrections are based on the new positions of the previously corrected particles. If that was the case, the solution would be creating a record of all corrections and apply them all at once after all the correcting calculation by taking the average of all the corrections to be applied. And that's exactly what Jacobi does.
And after refactoring, the test result on three-body test (3 particles stack in a row, which is the smallest unit test for the feedback loop) was extremely exciting: The particles eventually settled after a respectable period of bouncing. The point to be emphasize here is that the particles all eventually came to static, in which is exactly the behavior of a perfect elastic colliding environment.
However, heart breakingly, when moving on to field test (the actual simulation the engine performs: randomized particles, all being attracted to the center) with 100 objects, the solver appeared to be flawed. It was either the cluster never settles, or start fusing and compressing.

### Penetration Evaluation
Trying to evaluate the effectiveness of solvers, I found that penetration (the overlap of particles in a collision) to be an effective metric of evaluating it.
The evaluator records 3 fields: collision count, maximum penetration and average penetration.
In the end, average penetration appeared to be the most significant metric of evaluation. Though not confirmed with proof.

### Gravity Scaling
My teacher was teaching the $S(t) = S_0 + V_0t + \frac{1}{2} at^2$ thing to me, and in a sudden I realized my verlet solver was missing that. so I immediately checked out the previous commit where I have verlet and modified the integration. 

**before**: `m_data.pos[i] += vel + m_data.acc[i] * sq(dt);`
**after**:  `m_data.pos[i] += vel + m_data.acc[i] * sq(dt) * 0.5;`

After running a few tests, sure enough the solver become stabler. I thought I've found the truth, my teacher saved my solver. but then when I do a test with even smaller objects, it still explodes.
After which, I am suddenly strucked by inspiration again: multiplying it by 0.5f mitigated the problem, what about a smaller value? so I tried 0.1f, and sure enough, it mitigated again.
And that's when I realized the ultimate truth: it was never the solver's fault for being not powerful enough to separate the objects. the solver doesn't introduce energy, gravity does. my gravity accumulation was purely based on one Gravity constant, but I neglected to realize that gravity should scale with mass, thus object radius as well!!
now looking back, the * 0.5f, * 0.1f I added on the integration is merely just a scalar on the gravity constant to manually scale it down. all I have to do is to find the perfect gravity constant for one radius, and then derive the gravitational force by scaling that with the current radius.

### Euler vs Verlet
In the condition of enormous simulations where the floating point precision capacity of `vec2` (`f32`) is not enough anymore, and `dvec2` (`f64`) is required, Euler integration is proven better the Verlet.
The reason is obvious: only the positions need to be in double precision, and with Verlet, 2 `dvec2` are required: pos and prevPos. But with Euler, only pos need to be `dvec2`, and velocity can simply be vec2, since velocity never need that level of precision anyways.

## 2026-11-28 12:31:43:<br>Category: Development Report<br>Topic: Solver Refactor
The goal of this solver refactor was to increase solver stability and reduce substep count.
On that metric, the result was almost perfect: Minimum substep has droped to the absolute lowest: 1 substep, and the solver handles massive scale simulation with no catastrophic extremes.
*"Extreme" terminology here is defined as: The irregular behavior when particles are compressed under high pressure.*
However, the solver was still not perfect. There are still instabilities, also known as jittering present at the center. But without deliberate observation, the inperfection is almost unnoticable.
*After much experiment and contemplating, I genuinelly believe that under the constraints of 1 substep, 1 iteration, parallelizable, massive scale, a perfect solver with no instability and no extreme does not exist.*

And now, because the substep amount is reduced to 1 from the original 4, that means every update there are 4 times less computation required to perform, which means we can simulate 4 times more objects then before.
Behold, the new profile record:
Substep 1:
- 240000 objects
- 160 average fps

## 2026-11-30 22:27:56:<br>Category: Development Documentation<br>Topic: Grid System Refactor Overview
As the scale of the simulation has hit a point, a flaw of the original grid system design has slowly emerged.
As the quantity of the objects increses, to encompass them in the $[-1.0, 1.0)$ space, the radius of the objects need to decrease, thereby increasing the size of the grid system footprint, unfortunately drastically.
To put a number onto it, when the radius is $0.00006$, the grid side length - how much grid cells are on a side of the grid system - becomes a staggering number of $16384$. Which means there will be $268,435,456$ grid cell. For the index array alone this is going to take up $268,435,456 * 4 = 1073741824 B = 1073741 KB = 1073 MB$, a whole whopping Gigabyte! Let alone all the buffers required during construction of the grid system, and the potential destination array proposed by $[P09]$.
Therefore, a refactor of the grid system must be applied before the project can be truly scaled up.

### The Derivition New Design
Surprisingly, the new design actually don't require a full refactor. Instead, it is rather an expansion upon the original system.
The problem with the old design - flat index array - is that each grid are allocated indiscriminately, resulting in massive quantity of empty grids occuping space, hence the aforementioned footprint bloat.
The solution must be dynamic. There are no stable prediction of where the majority of the particles will be, provided that the engine must be generic, therefore any potential cases must be accounted for.
The solution cannot be per-grid specific. Since the entropy required to describe the grid distribution will, by definition, surpass the footprint it may save.
On that note, the solution becomes quite obvious: A chunk based system that dynamically allocate index array for non-empty chunks.
And given the current architecture, that solution actually fits it perfectly: The grid system is being rebuilt every update anyways, making the offset dynamic simply means another index array, but this time scaled down.

### The New Design
Instead of a flat index array, the entire grid system of side length $N_{total}$ is split into chunks of $N_{chunk}$ grid cells, each individually process the objects within it's range and allocate the index array if required.
The original 2 stage Radis Sort algorithm is still retained directly as the algorithm for constructing *the master grid - the grid of chunks*.
After which, each chunks are individually processed single threaded, each perform a brute force sort that produces the final chunk index array.
*This design is offically known as **\[P08\] 2-level Recursive Grid***.

### \[P09\] Destination Array
Along with P08 which directed the general orientation of the refactor, another proposal was adopted: \[P09\] Destination Array.
Instead of accepting a sorter callback function that individually manipulate the data, output the corresponding previous index of an object in the position array in *the destination buffer*, and perform the sorting operation in batch, for each individual buffer.
This approach offers respectable overhead reduction caused by cache misses during the sorting, and redundent write in the new design.

## 2026-11-30 22:29:41:<br>Category: Development Report<br>Topic: Infrastructure: Dynamic Memory Managing
A realization during the development of the grid system refactor was that the buffers used in the master grid construction can be reused in chunk construction.
That is indeed a exciting news, but that also means now a dynamic allocation system was now required.
Therefore has commenced the development of Infrastructure: Dynamic Memory Managing.
This infrastructure includes the DynamicArenaOverlay and the SpillBuffer.
Currently, the DyanmicArenaOverlay is not yet finished implementation, however had it's core logic complete. While the SpillBuffer is fully implemented.

## 2026-12-07 23:52:07:<br>Category: Development Report<br>Topic: Completion of Week 7
In this week, the grid system was refactored according to proposal \[P08\], \[P09\]. The refactor was targeted to increase the scale capacity of the simulation. *See detailed description in Grid System Refactor Overview.*
The refactor was applied on branch `euler` and haven't been integrated yet, so the current demo is still from last week, with some minor modification.
Some interesting new demos are also made in this week.

## 2026-12-09 13:44:09:<br>Category: Research Report<br>Topic: Theory-crafting Collision Update
Since collision solving must be spatially uniform, threads cannot just be distributed across all chunks blindly. *So this is when we need to use the task queue pattern that my infrastructure was designed for; until now it has been a flat pass for the grid sytem.*
To avoid race condition, adjacent grids cannot be updated simultaneously, that includes diagonal. And according to the square nature of the grid system, a 4 chunk update group system is the obvious solution. In detail, that is 4 chunks where one of them is pushed into task queue, and then after all of the chunk groups had been pushed in the task queue, another one chunk from each chunk group is pushed to the end of the task queue.
And for implementation simplicity, collision solving is going to operate on chunks instead of aggregate cells, since the latter does not have any performance benefit but increases complexity massively.
For my further optimization idea, we need to establish a theory: **The aggregate chunk each thread process at once should be maximized for ideal performance.** The reason for that is **context switch**. Although switching between metadata and dispatching tasks is rather negligible thanks to my mighty infrastructure, the cost of switching to a cold cache line and spend a few cache misses at the start of the process is the more significant cost.
On that note, it is also not ideal to have the size of chunk groups being too big, since then threads will be unevenly distributed and risk of the threads wraping around and thus race condition will be increased. *Although locks between chunk group passes can prevent race condition, the situation at the end where some threads are working and others are just waiting is still inefficient*.
So now the question is, what is the ideal number of chunk groups in total?

The next thing to determine is how to treat the edge cases:
- chunk edge cells
- chunk group edge chunks
- world edge chunk groups
What I am thinking is a dedicated function for each world edge, hard coded instead of dynamically branched.
Another question: update edge first or last?

---
## Top level dispatch
For top level dispatch of chunk groups, i think just doing row-major scan is the optimal. Since the number of chunk groups are so few and the scale is so big it hardly even worth thinking about memory sequence. Besides, top level dispatch need to manage the state of all directions, thus having no upstream direction information, so recursion don't work either.

## Chunk group
What follows is the second level chunk dispatch per chunk group, specifically the edge chunk groups. I am thinking about doing the same thing as top level - use row-column dispatch instead of morton, but since this is relatively deeper and is at the point where we actually care about memory, an optimization would be only to sacrifice the quadrents that have edge cells, and use normal morton dispatch for other quadrents that don't. since morton grid is inherently fractal thus unlimitedly recursive until primitive, there's zero overhead doing that.
i am actually also thinking about a second level savior: instead of sacrificing the entire quadrent, can we divide the quadrent even further? but that then introduces the problem of: when do we stop and how do we know when to stop?
Okay, since the morton grid recurse infinitely until primitive, we can just stop at primitive. But that stop check is still a branch though... but since it is only the edges paying this fee it is almost negligible.
For each chunk group I can encode the direction in template and use if constexpr to dispatch the direction of the quadrants, so there are absolute no runtime branches. though that's going to be a giant if constexpr chain...
Also, an optimization would be to instead of stoping at primitive, stop at 2x2 primitive and manually dispatch those, saving 1 branch per primitive.

## Chunk - inter chunk update
Ahhh there's another problem, because of course there is. the inter chunk cell update is still a problem... and since this time it is so microscale - this thing is percell - i absolutely cannot do recursion like I did for chunk group, let alone branching. what i am currently thinking is centralized lookup interface that finds the index array entry from a uvec2 parameter. doing so removes the branch, but it adds additional chunk lookup for the interior cells...
but suddenly i am structed by inspiration: since the size of each chunk is fixed, can i precalculate the index of the edge cells and loop though that... but it's even more branching though...
another wild idea: since each chunk only need to access a fixed strip of it's neighboring chunks, can i pre-fetch and cache the neighbor chunk's cells in a hashmap or something and just lookup from that?
okay i actually have another fascinating idea: shift everything toward the positive direction, make a copy of the offseted, expanded chunk and include the neighbor chunk cells. I know shifting it by one cell is sufficient to encompass the neighbor cells, but that messes up the morton grid, so im shifting it by 2 cells. But no, that still messees up the morton grid since morton must start at 0, 0. scrap this.
wait, what about having a local 2d array, storing the inter-chunk adjacent cells of each edge cells... since again the maximum size of a chunk is determined by hardware limit, and each edge cell can have at most 3 inter-chunk adjacent cell (im going to process that one corner manually outside of the loop), we can determine the size of the array at compile time, making the option of a stack array possible. 

## 2026-12-13 22:39:16:<br>Category: Personal Journal<br>Topic: TXParticleDynamics: The Expected Miracle
*As the benchmark result surpassed the expectation, one million objects slowly converge at the center of the screen. Staring at the run set of last day of development, I conclude the final completion of Project TXParticleDynamic.*
It is almost poetic, *maybe it is poetic*, at the last day of development, the unreal goal of one million particles simulated at real time was achieved.
> *"What I once thought was impossible is now impossible to be impossible."* 
That was my intrinsical conclusion yesterday.
And sure enough, the moment I've done all the planned optimization, the benchmark result told the miracle.
**This, is an expected miracle.**

Honestly, when I first started this project, I wasn't ready for such achievement.
My first attempt, TXPhysicsEngine, only ended up at 40,000 objects. It also used 20 threads, ran on the exact same machine as the one I used right now to benchmark TXParticleDynamics. Back then I though that was already the limit of optimization.
The researches I did, the open source projects I found online... none, had achieved more then 500,000 objects, let alone one million.
And yet, me, how naive, set such a *impossible* target, advertising to reach the limit of CPU performance. *"It will probably be another project where I look back and say how naive."* I said so to myself.
Because I wasn't expecting success, I wasn't expecting failure either. All of what I was concerning was to surpass the performance of my first engine, perhaps beat a few projects I saw online, and I'll be contented.
With that mindset, I started the development. Terra's environment of: *"Build anything you want."* really encouraged me to take on a challange like this, and with the price of a new laptop propelling me, I survived the first self-doubting period.
*Okay I was probably over stating the emotions, but what was true was that I never thought this is possible until very recently.*
Getting the first review was genuinelly the most exciting thing I had that week. Having someone reacting and genuinelly being impressed by my project, in which that I am also proud of was a feeling way too fantastic that it drove me doing projects all the way since the first day I started programming. But this time what is even better is that the reviewer **actually looked at my code, and she actually understood and and pointed out a problem!** That is an experience I've never had before other then AI reviews. Genuine thank you to the almighty reviewer Cloveian here. Since then, a new message on slack always excites me.
The first time I've seen a hope of achieveing that 1 million goal was the completion of the first grid system. Even though the number was still only 64000, it looked spectacular on the screen already. What is even more promising is that the entire grid system update took a measly 2% of the aggregate computational time. And after I profiled it, I immediately had a ton of optimizing ideas. That is when I started to realize that this engine might become incredibly fast in the future.
After then, I was interrupted by other side tasks such as graphics refactor and the entire ExpressiVector project. That period really had cleared my brain, and I was able to see something I couldn't seen before: physics and memory bandwidth.
Originally all I was concerning was raw computation.
But what I've realized, *(from python)*, was that instead of doing things faster, doing less things is more effective. Originally I have to use multiple substeps to prevent the cluster from exploding, but what if I can cut that number of substeps? Remember, each substep is one entire update done each frame, and those updates aren't exactly cheap.
So before optimizing the pipeline, I started optimizing the physics. And genuinelly that was the domain I struggle with. Overall I have not learned physics yet (I'm grade 10). But it is not the excuse of avoiding it. Remember, **Computer Scientist and Computer Engineer, I am proudly both.**
I setup unit test, propose hypotheses, implement solvers, observe phenomenons, conclude theories... That week I was really just having a really good time investigating.
However, my science self did not figure it out. Or say, he did not figure out a solution practical enough for me to implement.
So the engineer part of me took the pragmatic solution and realized that gravity should scale with radius since their mass scales, so then... everything just works, flawlessly.
Next, as for the second insight I couldn't see before: memory.
To me optimizing memory was important, but that was only for the cache line. I've not think of one day that the mere throughput of memory would become my bottleneck.
And with my hypothetical 1 million goal, the grid system index array took it's way. Therefore, I had to engineer an even more sophisticateed chunk grid system that dynamically skips empty chunks, thus preventing my L3 from blowing up.
At the end, after all the refactors are done, I shall finally implement the ultimate pipeline: The Collision Update Pipeline.
*It was the most conceptually complicated pipeline in the entire engine... or maybe I just forgot how horrifying that radix sort for grid sytsem was?*
During that time I am already having the blur vision that this entire thing is going to be extremely fast - provided all the optimization I was making.
I also learning numerous new optimizing techniques, such as variable caching and write back and yet even more branchless insights.
It was yesterday evening when I finally finished the Collision Update pipeline. There were several bugs - but after I fixed it, I did the benchmark.
The result was quite disappointing and yet also encouraging: 800,000 objects, 40 fps stable. That was not real time nor my goal. But tou know what is encouraging? the profiling result. Profiling showed that the collision update is only taking a tiny, Tiny 0.98%. That means, it is not my hyper-optimized pipeline being flawed, but instead something else.
Sure enough, right next to the two tiny blocks of collision update and grid system construction, is the giant updateObject_impl, updateGravity_impl *(I'm describing the flamegraph here)* taking up a whopping 47% of computation.
I smile at that. Why? Because I know that they are exactly the bottlenecks I desire: bottlenecks that are exceptionally easy to solve.
And that's what Physics Update Refactor was for.
After paralllelizing those 2 processes, the engine is finally completed.
*As the benchmark result surpassed the expectation, one million objects slowly converge at the center of the screen. Staring at the run set of last day of development, I conclude the final completion of Project TXParticleDynamic.*
> **In this world, some desire control, some desire miracle.**
> **Ones desire control are always encountering the unexpected; Ones desire miracle are always disappointed by the expected.**
> **TXParticleDynamics desire nothing, it's meaning of existance was to achieve the deserved glory.**
> **TXParticleDynamics, is an expected miracle.**




TXParticleDynamics TODO:
- Lua Test Suite - precision, object control
  - Investigate energy accumulation casued by substep decrement
- lua: params of camera
