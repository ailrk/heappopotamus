-- A Haskell program with a heap worth looking at: a Data.Map of records,
-- a list, a tree; it keeps changing (an IORef updated, the map grown),
-- for heappopotamus's GHC support.
--
--   toy-hs [N] [exit]
module Main (main) where

import Control.Concurrent (threadDelay)
import Control.Monad (forM_, when)
import Data.IORef
import qualified Data.Map.Strict as Map
import System.Environment (getArgs)

data Person = Person { name :: !String, age :: !Int } deriving Show

data Tree = Leaf | Node Tree !Int Tree

insert :: Int -> Tree -> Tree
insert x Leaf = Node Leaf x Leaf
insert x t@(Node l v r)
  | x < v = Node (insert x l) v r
  | x > v = Node l v (insert x r)
  | otherwise = t

size :: Tree -> Int
size Leaf = 0
size (Node l _ r) = size l + 1 + size r

main :: IO ()
main = do
  args <- getArgs
  let n = case args of (a : _) -> read a; _ -> 2000
      ends = drop 1 args == ["exit"]
  people <- newIORef (Map.fromList [(i, Person ("person-" ++ show i) (i `mod` 90)) | i <- [1 .. n]])
  let tree = foldr insert Leaf [(i * 7919) `mod` 100003 | i <- [1 .. n]]
  counter <- newIORef (0 :: Int)
  let loop round = do
        threadDelay 200000
        modifyIORef' counter (+ 1)
        modifyIORef' people (Map.insert (n + round) (Person ("late-" ++ show round) round))
        m <- readIORef people
        c <- readIORef counter
        when (round `mod` 10 == 0) $ putStrLn (show c ++ " " ++ show (Map.size m) ++ " " ++ show (size tree))
        when (not ends || round < 5) $ loop (round + 1)
  loop 1
  putStrLn "done"
