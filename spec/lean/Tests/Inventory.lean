import Lean
import EigenCore

open Lean

-- Walk command wrappers, including "set_option ... in" and mutual blocks.
-- Attributes are declaration modifiers, separate from the declaration id.
private partial def emitClaims (ns : Name) (cmd : Syntax) : IO Unit := do
  if cmd.isOfKind ``Parser.Command.«theorem» || cmd.isOfKind `Lean.Parser.Command.lemma then
    let id := cmd[1][0].getId
    let full := if id.getRoot == `_root_ then id.replacePrefix `_root_ .anonymous else ns ++ id
    IO.println s!"claim {full}"
  else
    for child in cmd.getArgs do
      emitClaims ns child

run_cmd do
  let mut paths : Array System.FilePath := #["EigenCore.lean"]
  for file in (← System.FilePath.readDir "EigenCore") do
    if file.path.extension == some "lean" then paths := paths.push file.path
  for path in paths do
    let tree ← Parser.testParseFile (← getEnv) path
    let mut scopes : List Name := []
    for cmd in tree[1].getArgs do
      let ns := scopes.headD .anonymous
      if cmd.isOfKind ``Parser.Command.namespace then
        scopes := (ns ++ cmd[1].getId) :: scopes
      else if cmd.isOfKind ``Parser.Command.section then
        scopes := ns :: scopes
      else if cmd.isOfKind ``Parser.Command.end then
        scopes := scopes.drop 1
      else
        emitClaims ns cmd
