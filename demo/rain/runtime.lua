if ObjectCounter < ObjectCount then
	for i = 1, SpawnRate do
		pd.createObject(rand(-1.0, 1.0), Y)
	end

	ObjectCounter = ObjectCounter + SpawnRate
end


pd.applyUniformGravity(0, -0.000001)
Y = Y + YIncrement