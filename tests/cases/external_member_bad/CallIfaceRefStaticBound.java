interface BoundStaticIfaceRefFn {
    int get();
}

class CallIfaceRefStaticBound {
    public static void main(String[] args) {
        AIMethodRefEdgeImpl impl = new AIMethodRefEdgeImpl();
        BoundStaticIfaceRefFn fn = impl::code;
        System.out.println(fn.get());
    }
}
