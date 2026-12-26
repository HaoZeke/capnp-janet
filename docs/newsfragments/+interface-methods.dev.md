An interface declared in the requested file adds that interface id.
1 walk enters at most 64 interfaces.
Entering an interface reads that interface's methods.
The walk starts at that interface.
The walk then enters superclasses depth first, in direct superclass list order.
The walk enters each interface at most 1 time.
The walk stops after 64 interfaces have been entered.
The methods table is added when that walk reads a method.
The direct superclass ids are added when that interface declares a superclass.
codegen-features.janet has 0 interface forms.
