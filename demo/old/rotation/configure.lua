pd.param.SubstepCount = 1
pd.param.ObjectRadius = 0.001
--pd.config.Gravity = 0.0000002
pd.config.Gravity = 0.000008
--pd.config.Gravity = 0.000004
pd.param.MaxEntityCount = 800000
--pd.config.Restitution = 0.0
pd.config.Friction = 0.99

ObjectCount = 160000
SpawnRate = 400
Velocity = 0.001

math.randomseed(65536)
function rand(min, max)
	return math.random() * (max - min) + min
end
function randCoord(range)
	return rand(-range, range), rand(-range, range)
end
function randPolar(min, max)
	local degree = rand(0, 6.283185307)
	local length = rand(min, max)
	return math.cos(degree) * length, math.sin(degree) * length
end

function length(x, y)
	return math.sqrt(x ^ 2 + y ^ 2)
end
function normalize(x, y)
	local len = length(x, y)
	return x / len, y / len
end
function leftPerp(x, y)
	return -y, x
end
function rightPerp(x, y)
	return y, -x
end