This three-instruction decoder fixture was written for the framework. It has
no game data. The listed instructions are MOVEQ #1,D0, NOP and RTS at $200.
For the optional decoder CLI, supply a synthetic image containing those six
bytes at $200 through --rom; game-owned listing exports belong in build trees.
