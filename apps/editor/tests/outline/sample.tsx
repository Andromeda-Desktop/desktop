type Props = { title: string };

export function Card({ title }: Props) {
  return <div>{title}</div>;
}

const Item = () => <li />;
