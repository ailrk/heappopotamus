{-# LANGUAGE GADTs, PatternSynonyms, RankNTypes, StrictData, TypeFamilies #-}
-- Records of every shape GHC lays out in its own way, one object of each constructor, each field with a value of its own:
-- tests/records.py knows which field has which, and looks whether heappopotamus gives it that name.
--
--   toy-hs-records
module Main (main) where

import Control.Concurrent (threadDelay)
import Control.Concurrent.MVar
import GHC.Conc (TVar, newTVarIO)
import Control.Monad (forM_)
import Data.IORef
import Data.Int
import Data.Word
import System.Environment (getArgs)
import System.Mem (performMajorGC)
import Unexported

-- strict numbers are kept in the object itself; pointers come first, whatever the order here
data Plain = Plain { pAge :: Int, pName :: String, pRatio :: Double, pFlag :: Bool, pWord :: Word, pLazy :: ~Int, pChar :: Char }

-- what is unwrapped, and wrapped again by the selector
data Refs = Refs { rNumber :: Int, rTVar :: TVar Int, rIORef :: IORef Int, rMVar :: MVar Int, rMaybe :: Maybe Int }

newtype Wrapped = Wrapped { unWrapped :: Int }
newtype Named = Named { unNamed :: String }
data Newtypes = Newtypes { nCount :: Wrapped, nName :: Named }

-- records and pairs unpacked into the object
data Point = Point { px :: Int, py :: Int }
data Line = Line { from :: {-# UNPACK #-} Point, to :: {-# UNPACK #-} Point, label :: String }
data Tour = Tour { first :: {-# UNPACK #-} Line, stops :: Int }
data Pairs = Pairs { created :: {-# UNPACK #-} (Int, Int), other :: Int }
data Loose = Loose Int String
data Mixed = Mixed { mLoose :: {-# UNPACK #-} Loose, mLast :: Int }

-- smaller than a word: several in one
data Small = Small { s8 :: Int8, s16 :: Word16, s32 :: Int32, sFloat :: Float, sText :: String, sW8 :: Word8 }
data Colour = Colour Word8 Word8 Word8
data Painted = Painted { colour :: {-# UNPACK #-} Colour, thick :: Int }

-- several constructors, a field in some of them, not at one place
data Shape
  = Circle { radius :: Double, tag :: String }
  | Square { tag :: String, corner :: String, side :: Double, extra :: Int }
  | Nowhere { reason :: String }

-- one that isn't unpacked, as there are several constructors
data Picture = Blank | Photo Int Int Int Int
data Framed = Framed { inFrame :: Picture, wide :: Int }

-- more than a pointer's tag can count
data Many
  = M0 | M1 { m :: Int } | M2 { k :: String, m :: Int } | M3 | M4 | M5 | M6 { k :: String }
  | M7 { z :: Int, m :: Int } | M8 { m :: Int, k :: String } | M9 { z :: Int }

-- one unpacked of several constructors: GHC keeps a number and room for either
data Either' = L Int | R Int
data Sum = Sum { sumOf :: {-# UNPACK #-} Either', sumLast :: Int }

-- the fields of one type only by its name, not of all that Typeable has under it
data family Fam a
data instance Fam Int = FI { fiA :: Int, fiB :: Int }
data instance Fam Bool = FB0 | FB { fbA :: Int, fbB :: Int }
data G a where
  GI :: { gA :: Int, gB :: String } -> G Int
  GB :: { gC :: Int, gB' :: String } -> G Bool

-- the first one has no names; and as the types say that an H Bool is never an HI, the selectors don't look whether it is
data H a where
  HI :: Int -> String -> H Int
  HB :: { hC :: Int, hD :: String } -> H Bool

data Op = (:+:) { left :: Int, (+++) :: Int, größe' :: Int, _under :: Int }
data Param a = Param { pa :: a, pb :: Maybe a }
-- (Typeable has no such type: and beside the GADTs above nothing says that this is none; Unexported has one without them)
data Rank = Rank { poly :: forall a. a -> a, afterPoly :: Int }

-- a pattern's fields are no object's
pattern Swapped :: Int -> Int -> Point
pattern Swapped { sx, sy } = Point sy sx

data Positional = Positional Int String

data Any = forall a. Any a

keep :: Int -> IO [Any]
keep n = do
  tvar <- newTVarIO (n + 1)
  ref <- newIORef (n + 2)
  mvar <- newMVar (n + 3)
  let s i = let text = "s" ++ show (n + i) in length text `seq` text
      p i = Point (n + i) (n + i + 1)
  sequence
    [ this (Plain (n + 1) (s 2) (fromIntegral n + 0.5) True (fromIntegral n + 4) (n + 5) 'q')
    , this (Refs (n + 9) tvar ref mvar (Just (n + 4)))
    , this (Newtypes (Wrapped (n + 1)) (Named (s 2)))
    , this (Line (p 1) (p 3) (s 5))
    , this (Tour (Line (p 1) (p 3) (s 5)) (n + 6))
    , this (Pairs (n + 1, n + 2) (n + 3))
    , this (Mixed (Loose (n + 1) (s 2)) (n + 3))
    , this (Small (-8) (fromIntegral n + 16) (-32) (fromIntegral n + 0.25) (s 5) 200)
    , this (Painted (Colour 1 2 3) (n + 4))
    , this (Circle (fromIntegral n + 0.5) (s 2))
    , this (Square (s 1) (s 2) (fromIntegral n + 0.75) (n + 4))
    , this (Nowhere (s 1))
    , this (Framed (Photo (n + 1) (n + 2) (n + 3) (n + 4)) (n + 5))
    , this (M1 (n + 1)), this (M2 (s 1) (n + 2)), this (M6 (s 1)), this (M7 (n + 1) (n + 2)), this (M8 (n + 1) (s 2)), this (M9 (n + 1))
    , this (Sum (if even n then L n else R n) (n + 2))
    , this (FI (n + 1) (n + 2)), this (FB (n + 1) (n + 2))
    , this (GI (n + 1) (s 2)), this (GB (n + 1) (s 2))
    , this (HI (n + 1) (s 2)), this (HB (n + 1) (s 2))
    , this ((:+:) (n + 1) (n + 2) (n + 3) (n + 4))
    , this (Param (s 1) (Just $! s 2))
    , this (Rank id (n + 1))
    , this (Positional (n + 1) (s 2))
    , this (hidden n), this (ranked n), this (classy n)
    ]
  where
    this x = x `seq` return (Any x)
{-# NOINLINE keep #-}

main :: IO ()
main = do
  args <- getArgs
  kept <- keep (1000 + length args) >>= newIORef
  readIORef kept >>= mapM_ (\(Any a) -> a `seq` return ())
  performMajorGC
  putStrLn "ready"
  forM_ [1 :: Int ..] $ \_ -> do
    threadDelay 100000
    n <- length <$> readIORef kept
    if n == 0 then putStrLn "gone" else return ()
