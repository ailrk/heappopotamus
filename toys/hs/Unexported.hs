{-# LANGUAGE RankNTypes, StrictData #-}
-- records whose fields nobody outside can name
module Unexported (Hidden, hidden, Ranked, ranked, Classy, classy) where

data Hidden = Hidden { hInt :: Int, hText :: String, hRatio :: Double }
data Ranked = Ranked { hPoly :: forall a. a -> a, hAfter :: Int }
-- fields that want a class's functions
data Classy = Classy { hShow :: forall a. Show a => a -> String, hBoth :: forall a. (Show a, Ord a) => a -> a -> String, hPlain :: Int }

hidden :: Int -> Hidden
hidden n = let text = 's' : show (n + 2) in length text `seq` Hidden (n + 1) text (fromIntegral n + 0.125)
{-# NOINLINE hidden #-}

ranked :: Int -> Ranked
ranked n = Ranked id (n + 1)
{-# NOINLINE ranked #-}

classy :: Int -> Classy
classy n = Classy show (\a b -> show (max a b)) (n + 1)
{-# NOINLINE classy #-}
