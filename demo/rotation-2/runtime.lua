if ObjectCounter < ObjectCount then
	for i = 1, SpawnRate do
		-- local x, y = randPolar(0.0001, 1.414)
		local x, y = randCoord(1.0)
		--local vx, vy = randCoord(0.004)
		--pd.createObject(x, y, vx, vy)
		pd.createObject(x, y)
	end
	ObjectCounter = ObjectCounter + SpawnRate
end
pd.applyRotationalForce( 0.00002,  0.0,  0.0)
pd.applyRotationalForce(-0.00002,  1.0,  1.0)
pd.applyRotationalForce(-0.00002,  1.0, -1.0)
pd.applyRotationalForce(-0.00002, -1.0, -1.0)
pd.applyRotationalForce(-0.00002, -1.0,  1.0)