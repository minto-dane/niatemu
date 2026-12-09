---- MODULE PtyStream ----
EXTENDS Naturals, Sequences

CONSTANTS Capacity, MaxInput
VARIABLES nextInput, stored, output

vars == <<nextInput, stored, output>>

PrefixSequence(n) == [i \in 1..n |-> i]

TypeInvariant ==
    /\ nextInput \in 0..MaxInput
    /\ stored \in Seq(1..MaxInput)
    /\ output \in Seq(1..MaxInput)

BoundedInvariant == Len(stored) <= Capacity

OrderedInvariant == output \o stored = PrefixSequence(nextInput)

Init ==
    /\ nextInput = 0
    /\ stored = <<>>
    /\ output = <<>>

Produce ==
    /\ nextInput < MaxInput
    /\ Len(stored) < Capacity
    /\ stored' = Append(stored, nextInput + 1)
    /\ nextInput' = nextInput + 1
    /\ output' = output

Consume ==
    /\ Len(stored) > 0
    /\ output' = Append(output, Head(stored))
    /\ stored' = Tail(stored)
    /\ nextInput' = nextInput

Next == Produce \/ Consume

Spec == Init /\ [][Next]_vars /\ WF_vars(Produce) /\ WF_vars(Consume)

EventuallyComplete == <>(nextInput = MaxInput /\ stored = <<>> /\ output = PrefixSequence(MaxInput))
====
