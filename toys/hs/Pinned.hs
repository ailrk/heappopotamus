{-# LANGUAGE BangPatterns #-}
module Main where
-- a ByteString of 2,000 bytes made again and again, as by a program that reads files or sockets: a collection comes thousands of
-- times a second, and most of what outlives one is such bytes. 1,000 people stay, whose names say their numbers
import Control.Concurrent
import Control.Monad
import qualified Data.ByteString as B
import qualified Data.ByteString.Char8 as C
import Data.IORef

data Person = Person { num :: !Int, name :: !C.ByteString, box :: !(IORef C.ByteString) }

main :: IO ()
main = do
  people <- forM [1000 .. 1999] $ \i -> Person i (C.pack ('n' : show i)) <$> newIORef C.empty
  _ <- forkIO $ forever $ forM_ people $ \p -> do
    let !b = B.replicate 2000 (fromIntegral (num p))
    writeIORef (box p) $! if B.length b == 0 then b else C.append (name p) (C.replicate 40 ' ')
  threadDelay 600000000
  print (sum (map num people))
